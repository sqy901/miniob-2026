#!/usr/bin/env python3
"""TEXT boundary, SQLite differential, transport, MVCC and recovery checks.

python -B test/case/phase3_text_test.py --out /tmp/miniob-phase3-results
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import random
import re
import sqlite3
import tempfile

from phase1_test import Server


def query(client, sql):
    client.sendall(sql.encode() + b'\0')
    data = bytearray()
    while b'\0' not in data:
        part = client.recv(65536)
        if not part:
            raise RuntimeError('server disconnected')
        data.extend(part)
    # Preserve TEXT whitespace and empty strings, unlike a generic .strip().
    return data.split(b'\0', 1)[0].decode().removesuffix('\n')


def literal(value):
    if value is None:
        return 'null'
    if isinstance(value, str):
        return "'" + value + "'"
    return str(value)


def truncate(value):
    return value.encode()[:4096].decode() if value is not None else None


class Checks:
    def __init__(self, client, mode, report):
        self.client, self.mode, self.report = client, mode, report

    def check(self, sql, expected='SUCCESS', client=None, sort=False):
        raw = query(client or self.client, sql)
        if isinstance(expected, str):
            actual = raw
        else:
            actual = raw.partition('\n')[2]
            expected = '\n'.join(' | '.join('NULL' if v is None else str(v) for v in row) for row in expected)
            if sort:
                actual = '\n'.join(sorted(actual.splitlines()))
                expected = '\n'.join(sorted(expected.splitlines()))
        ok = raw != 'FAILURE' and actual == expected if expected != 'FAILURE' else raw == expected
        self.report.append({'mode': self.mode, 'sql': sql, 'passed': ok,
                            'expected': expected, 'actual': actual})
        if not ok:
            raise AssertionError(f'{self.mode}: {sql[:160]}: expected {expected[:160]!r}, actual {actual[:160]!r}')
        return raw

    def condition(self, name, actual):
        self.report.append({'mode': self.mode, 'sql': name, 'passed': bool(actual)})
        if not actual:
            raise AssertionError(name)


def kill_and_restart(server, checks):
    server.process.kill()
    server.process.wait(timeout=10)
    for client in server.clients:
        client.close()
    server.clients.clear()
    server.output.close()
    checks.client = server.start()


def exercise(server, report):
    t = Checks(server.start(), server.mode, report)
    q = t.check
    try:
        # Run the repository's public TEXT case against an independent oracle.
        public = Path(__file__).parent / 'test/primary-text.test'
        with sqlite3.connect(':memory:') as oracle:
            for line in public.read_text().splitlines():
                sql = line.removeprefix('-- sort ').strip()
                if not sql or sql.startswith('--'):
                    continue
                stored_sql = re.sub(r"'([^']*)'", lambda m: literal(truncate(m[1])), sql)
                cursor = oracle.execute(stored_sql)
                q(sql, cursor.fetchall() if cursor.description else 'SUCCESS', sort=line.startswith('-- sort '))
        q('drop table text_table;')
        q('create table text_table(id int,info text nullable);')
        q('create unique index idx_id on text_table(id);')
        q('desc text_table;', [('id', 'ints', 4), ('info', 'texts', 4096)])
        values = ['', 'a', '  padded text  ', 'b' * 4095, 'c' * 4096,
                  'd' * 4097, 'e' * 12000, '数据库' * 455 + 'xyz', None]
        for i, value in enumerate(values):
            q(f'insert into text_table values({i},{literal(value)});')
            q(f'select info from text_table where id={i};', [(truncate(value),)])
        q('insert into text_table values(100,123);', 'FAILURE')
        q('update text_table set info=123 where id=0;', 'FAILURE')
        q('create index no_text_index on text_table(info);', 'FAILURE')
        q("update text_table set info='replacement' where id=1;")
        q('update text_table set info=null where id=1;')
        q('select info from text_table where id=1;', [(None,)])
        q("update text_table set info='' where id=1;")
        q('select info from text_table where id=1;', [('',)])
        q("select id from text_table where info='' order by id;", [(0,), (1,)])
        q('select id from text_table where info is null;', [(8,)])
        q('select id from text_table where info=null;', [])
        q("select id from text_table where info='" + 'e' * 12000 + "';", [])
        q("select id from text_table where info='" + 'e' * 4096 + "';", [(6,)])
        q("insert into text_table values(30,'" + 'z' * 4096 + "'),(0,'conflict');", 'FAILURE')
        q('select id from text_table where id=30;', [])

        # More than a page of text in a single row and more than 8 KiB per SQL request.
        q('create table wide_text(id int,a text,b text,c text);')
        big = ['a' * 4096, 'b' * 4096, 'c' * 4096]
        q('insert into wide_text values(1,' + ','.join(literal(s) for s in big) + ');')
        q('select * from wide_text;', [(1, *big)])
        meta = json.loads((server.work / 'miniob/db/sys/wide_text.table').read_text())
        fields = [f for f in meta['fields'] if f['visible']]
        t.condition('TEXT rows store fixed references, not 4096-byte inline bodies',
                    [f['len'] for f in fields] == [4, 16, 16, 16])
        q('update wide_text set b=' + literal('short') + ' where id=1;')
        big[1] = 'short'
        q('select * from wide_text;', [(1, *big)])
        # Fragment the request around the old 8192-byte boundary.
        request = ("insert into text_table values(31,'" + 'f' * 10000 + "');\0").encode()
        for start in range(0, len(request), 997):
            t.client.sendall(request[start:start + 997])
        data = bytearray()
        while b'\0' not in data:
            data.extend(t.client.recv(65536))
        t.condition('fragmented long request succeeds', data.split(b'\0', 1)[0] == b'SUCCESS\n')
        q('select info from text_table where id=31;', [('f' * 4096,)])

        # Differential queries also exercise owned TEXT Values in sort/group/min/max/join.
        oracle = sqlite3.connect(':memory:')
        oracle.execute('create table diff(id int,k int,info text,note text)')
        q('create table diff(id int,k int,info text nullable,note text);')
        q('create unique index diff_id on diff(id);')
        q('create index diff_kid on diff(k,id);')
        rng = random.Random(20261207)
        choices = [None, '', '  spaced  ', 'alpha', 'beta', 'x' * 4095, 'y' * 4096, 'z' * 4097]
        rows = [(i, rng.randrange(7), rng.choice(choices), rng.choice(['', 'note', 'n' * 4200]))
                for i in range(100)]
        oracle.executemany('insert into diff values(?,?,?,?)',
                           [(i, k, truncate(s), truncate(n)) for i, k, s, n in rows])
        for start in range(0, len(rows), 10):
            sql_rows = ['(' + ','.join(literal(v) for v in row) + ')' for row in rows[start:start + 10]]
            q('insert into diff values' + ','.join(sql_rows) + ';')

        def compare(sql):
            q(sql, oracle.execute(sql).fetchall())

        compare('select id,k,info,note from diff order by id;')
        compare('select id,info from diff order by info,id;')
        compare('select info,count(*) from diff group by info order by info;')
        compare('select min(info),max(info),count(info) from diff;')
        for k in range(7):
            compare(f'select id,info from diff where k={k} order by id;')
            compare(f'select id from diff where k={k} and info is null order by id;')
        for s in ['', 'alpha', 'beta', 'y' * 4096, 'z' * 4097]:
            for op in ['=', '<', '>']:
                compare(f'select id from diff where info{op}{literal(s)} order by id;')
        for sql in ["update diff set info='new' where k=1;",
                    "update diff set info='" + 'u' * 5000 + "' where k=2;",
                    'update diff set info=null where k=3;',
                    "update diff set note='' where k=4;", 'delete from diff where k=5;']:
            q(sql)
            if sql.startswith('update diff set info=') and 'u' * 5000 in sql:
                sql = sql.replace('u' * 5000, 'u' * 4096)
            oracle.execute(sql)
        compare('select id,k,info,note from diff order by id;')
        compare('select info,count(*) from diff group by info order by info;')
        q('create table text_peer(id int,info char(8));')
        q("insert into text_peer values(1,'new'),(2,'alpha'),(3,'');")
        oracle.execute('create table text_peer(id int,info text)')
        oracle.executemany('insert into text_peer values(?,?)', [(1, 'new'), (2, 'alpha'), (3, '')])
        compare('select diff.id,text_peer.id from diff inner join text_peer on diff.info=text_peer.info '
                'order by diff.id,text_peer.id;')
        expected = oracle.execute('select id,k,info,note from diff order by id').fetchall()
        oracle.close()

        if server.mode == 'mvcc':
            q('begin;')
            q("update text_table set info='uncommitted' where id=0;")
            q('rollback;')
            q('select info from text_table where id=0;', [('',)])
            q('begin;')
            q("insert into text_table values(99,'uncommitted');")
            q('rollback;')
            q('select id from text_table where id=99;', [])
            other = server.connect()
            q('begin;')
            q('select info from text_table where id=0;', [('',)])
            q("update text_table set info='new version' where id=0;", client=other)
            q('select info from text_table where id=0;', [('',)])
            q('commit;')
            q('select info from text_table where id=0;', [('new version',)])
            other.close()
            server.clients.remove(other)

        # Concurrent append/read must not race through a shared file seek position.
        q('create table concurrent_text(id int,info text);')
        clients = [server.connect() for _ in range(4)]
        def worker(n):
            checker = Checks(clients[n], server.mode + '-concurrent', report)
            for i in range(8):
                key = n * 100 + i
                s = str(key) + '-' + chr(97 + n) * 4000
                checker.check(f'insert into concurrent_text values({key},{literal(s)});')
                checker.check(f'select info from concurrent_text where id={key};', [(s,)])
        with ThreadPoolExecutor(max_workers=4) as pool:
            list(pool.map(worker, range(4)))
        for client in clients:
            client.close()
            server.clients.remove(client)
        q('select count(*) from concurrent_text;', [(32,)])

        q('create table text_checkpoint(id int);')
        server.stop()
        t.client = server.start()
        q('select id,k,info,note from diff order by id;', expected)
        q('select * from wide_text;', [(1, *big)])
        q('select info from text_table where id=31;', [('f' * 4096,)])
        q('drop table wide_text;')
        t.condition('DROP TABLE removes the TEXT payload file',
                    not (server.work / 'miniob/db/sys/wide_text.lob').exists())
        q('create table wide_text(id int,info text);')
        q("insert into wide_text values(1,'recreated');")
        q('select * from wide_text;', [(1, 'recreated')])
    finally:
        server.stop()


def recovery(server, report):
    t = Checks(server.start(), 'mvcc-text-crash', report)
    q = t.check
    try:
        q('create table durable_text(id int,a text,b text);')
        q('create unique index durable_id on durable_text(id);')
        old = 'o' * 4096
        q(f'insert into durable_text values(1,{literal(old)},{literal("original")});')
        q('begin;')
        q('update durable_text set a=' + literal('n' * 4096) + ' where id=1;')
        q("insert into durable_text values(2,'pending','pending');")
        other = server.connect()
        q('select id from durable_text;', [(1,)], client=other)
        kill_and_restart(server, t)
        q('select * from durable_text;', [(1, old, 'original')])
        q("insert into durable_text values(2,'available','after recovery');")
        q('update durable_text set b=' + literal('r' * 5000) + ' where id=1;')
        kill_and_restart(server, t)
        q('select a,b from durable_text where id=1;', [(old, 'r' * 4096)])
        q('select a,b from durable_text where id=2;', [('available', 'after recovery')])

        # A nonempty root can also split after the last checkpoint. Both the
        # unique composite index and TEXT references must survive replay.
        q('create table split_text(id int,k char(100),body text);')
        q('create unique index split_key on split_text(k,id);')
        q("insert into split_text values(0,'seed','seed');")
        q('create table split_checkpoint(id int);')
        for start in range(1, 161, 20):
            rows = [f"({i},'{str(i).zfill(100)}','body{i}')" for i in range(start, start + 20)]
            q('insert into split_text values' + ','.join(rows) + ';')
        kill_and_restart(server, t)
        q('select count(*) from split_text;', [(161,)])
        for i in [1, 80, 160]:
            q(f"select body from split_text where k='{str(i).zfill(100)}' and id={i};", [(f'body{i}',)])
        q(f"insert into split_text values(80,'{str(80).zfill(100)}','duplicate');", 'FAILURE')
    finally:
        server.stop()


def main():
    repo = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, default=repo / 'build_debug')
    parser.add_argument('--out', type=Path, default=Path('/tmp/miniob-phase3-results'))
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    config = args.out.resolve() / 'observer.ini'
    config.write_text('[LOG]\nLOG_FILE_NAME=observer.log\nLOG_FILE_LEVEL=2\nLOG_CONSOLE_LEVEL=1\n')
    binary = args.build.resolve() / 'bin/observer'
    checks, errors = [], []
    for mode in ['vacuous', 'mvcc']:
        try:
            with tempfile.TemporaryDirectory(prefix='mob-text-') as work:
                exercise(Server(binary, config, Path(work), mode, args.out.resolve() / (mode + '.log')), checks)
        except Exception as exc:
            errors.append({'mode': mode, 'error': repr(exc)})
            print(mode, repr(exc), flush=True)
    try:
        with tempfile.TemporaryDirectory(prefix='mob-text-crash-') as work:
            recovery(Server(binary, config, Path(work), 'mvcc', args.out.resolve() / 'crash.log'), checks)
    except Exception as exc:
        errors.append({'mode': 'mvcc-crash', 'error': repr(exc)})
        print('mvcc-crash', repr(exc), flush=True)
    result = {'passed': not errors and all(c['passed'] for c in checks),
              'check_count': len(checks), 'errors': errors, 'checks': checks}
    (args.out / 'phase3_report.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps({k: result[k] for k in ['passed', 'check_count', 'errors']}, ensure_ascii=False))
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
