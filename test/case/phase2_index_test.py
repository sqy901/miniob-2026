#!/usr/bin/env python3
"""UNIQUE/composite-index SQL regression and SQLite differential tests.

python test/case/phase2_index_test.py --out /tmp/miniob-phase2-results
Optionally add --legacy-binary PATH to verify pre-change index compatibility.
"""
import argparse
import json
from pathlib import Path
import random
import sqlite3
import tempfile

from phase1_test import Server, query


def cell(value):
    if value is None:
        return 'NULL'
    if isinstance(value, float):
        return f'{value:.2f}'.rstrip('0').rstrip('.')
    return str(value)


class Checks:
    def __init__(self, client, mode, report):
        self.client, self.mode, self.report = client, mode, report

    def check(self, sql, expected='SUCCESS', client=None):
        raw = query(client or self.client, sql)
        if isinstance(expected, str):
            actual = raw
        else:
            actual = [[v.strip() for v in row.split('|')] for row in raw.splitlines()[1:]]
            if raw == 'FAILURE':
                actual = raw
            expected = [[cell(v) for v in row] for row in expected]
        ok = actual == expected
        self.report.append({'mode': self.mode, 'sql': sql, 'passed': ok,
                            'expected': expected, 'actual': actual})
        if not ok:
            raise AssertionError(f'{self.mode}: {sql}\nexpected {expected!r}\nactual {actual!r}')
        return raw


def exercise(server, report):
    t = Checks(server.start(), server.mode, report)
    q = t.check
    try:
        # Online failure examples, plus both DDL orderings (before/after data).
        q('create table unique_table(id int,col1 int,col2 int);')
        q('insert into unique_table values(1,1,1);')
        q('create unique index index_id on unique_table(id);')
        q('insert into unique_table values(1,2,2);', 'FAILURE')
        q('insert into unique_table values(2,2,2);')
        q('create index plain_idx on unique_table(col1);')
        q('create unique index col2_unique on unique_table(col2);')
        q('insert into unique_table values(3,3,2);', 'FAILURE')
        q('select id from unique_table where col1=3;', [])
        q('insert into unique_table values(3,3,3),(4,4,2);', 'FAILURE')
        q('select id from unique_table order by id;', [(1,), (2,)])
        q('select id from unique_table where col1=3;', [])
        q('update unique_table set id=7;', 'FAILURE')
        q('select id,col1,col2 from unique_table order by id;', [(1, 1, 1), (2, 2, 2)])
        q('update unique_table set id=1 where id=2;', 'FAILURE')
        q('update unique_table set col1=9 where id=1;')
        q('select id from unique_table where col1=9;', [(1,)])
        q('update unique_table set id=1 where id=1;')
        q('delete from unique_table where id=1;')
        q('insert into unique_table values(1,1,1);')
        q('select id from unique_table where id=1;', [(1,)])

        q('create table multi_index(id int,col1 int,col2 float,col3 char(4),col4 date,col5 int,col6 int);')
        q('create index i_1_12 on multi_index(col1,col2);')
        q('create index i_date on multi_index(col4,col3,col1);')
        sql = 'explain select id from multi_index where col1=2;'
        plan = query(t.client, sql)
        used = 'INDEX_SCAN' in plan.upper() and 'i_1_12' in plan.lower()
        report.append({'mode': server.mode, 'sql': sql, 'passed': used,
                       'expected': 'INDEX_SCAN on i_1_12', 'actual': plan})
        if not used:
            raise AssertionError('Composite leading-column index was not selected: ' + plan)
        q("insert into multi_index values(1,2,3.5,'ab','2024-02-29',5,6),(2,2,3.5,'ab','2024-02-29',7,8);")
        q('select id from multi_index where col1=2 order by id;', [(1,), (2,)])
        q("select id from multi_index where col4='2024-02-29' order by id;", [(1,), (2,)])
        q('update multi_index set col2=4.5 where id=2;')
        q('select id from multi_index where col1=2 and col2=4.5;', [(2,)])
        q('create unique index bad_fields on multi_index(col1,col1);', 'FAILURE')
        q('create index bad_fields on multi_index(no_field,col1);', 'FAILURE')
        q('create index bad_fields on no_table(id);', 'FAILURE')
        q('create index i_1_12 on multi_index(id);', 'FAILURE')

        q('create table duplicate_data(id int,k int);')
        q('insert into duplicate_data values(1,4),(2,4);')
        q('create unique index retry_index on duplicate_data(k);', 'FAILURE')
        q('insert into duplicate_data values(3,4);')
        q('delete from duplicate_data where id>1;')
        q('create unique index retry_index on duplicate_data(k);')
        q('insert into duplicate_data values(4,4);', 'FAILURE')

        q('create table composite(id int,a int nullable,b char(8) nullable,d date nullable);')
        q('create unique index uq_ab on composite(a,b);')
        q('create index ix_bda on composite(b,d,a);')
        q("insert into composite values(1,1,'x','2024-02-29'),(2,1,'y','2024-03-01');")
        q("insert into composite values(3,2,'x','2024-03-02');")
        q("insert into composite values(4,1,'x','2024-03-03');", 'FAILURE')
        q("update composite set b='x' where id=2;", 'FAILURE')
        q("select id from composite where a=1 and b='y';", [(2,)])
        q("update composite set b='z' where id=2;")
        q("insert into composite values(4,1,'y','2024-03-03');")
        q("insert into composite values(5,1,null,null),(6,1,null,null),(7,null,'x',null),(8,null,'x',null);")
        q('select id from composite where a=1 order by id;', [(1,), (2,), (4,), (5,), (6,)])
        q("select id from composite where b='x' order by id;", [(1,), (3,), (7,), (8,)])
        q("select id from composite where b='xxxxxxxxx';", [])
        q('select id from composite where a is null order by id;', [(7,), (8,)])
        q('create unique index retry_ab on composite(a,b);')
        q("create unique index duplicate_b on composite(b);", 'FAILURE')
        q("insert into composite values(9,9,'x',null);")

        for name, kind, value, duplicate in [('chars', 'char(4)', "'xy'", "'xy'"),
                                              ('dates', 'date', "'2024-2-29'", "'2024-02-29'"),
                                              ('floats', 'float', '0.0', '-0.0')]:
            q(f'create table uq_{name}(id int,k {kind} nullable);')
            q(f'create unique index uq on uq_{name}(k);')
            q(f'insert into uq_{name} values(1,{value});')
            q(f'insert into uq_{name} values(2,{duplicate});', 'FAILURE')
            q(f'insert into uq_{name} values(3,null),(4,null);')
            q(f'select id from uq_{name} where k={value};', [(1,)])

        # Independent oracle: wide composite keys force splits over several levels.
        oracle = sqlite3.connect(':memory:')
        oracle.execute('create table diff(id int,a int,b text,f float,d text)')
        q('create table diff(id int,a int nullable,b char(160) nullable,f float,d date);')
        q('create index ix_ab on diff(a,b,f,d);')
        q('create index ix_fa on diff(f,a,b);')
        q('create index ix_da on diff(d,a);')
        rng = random.Random(20261206)
        rows = [(i, None if i % 17 == 0 else rng.randint(-7, 7),
                 None if i % 19 == 0 else rng.choice(['a', 'ab', 'long', 'z']),
                 rng.randint(-24, 24) / 4, f'2024-03-{i % 28 + 1:02d}') for i in range(500)]
        oracle.executemany('insert into diff values(?,?,?,?,?)', rows)
        for start in range(0, len(rows), 20):
            literals = [str(row).replace('None', 'null') for row in rows[start:start + 20]]
            q('insert into diff values' + ','.join(literals) + ';')

        def compare(sql):
            q(sql, oracle.execute(sql).fetchall())

        for a in range(-8, 9):
            compare(f'select id from diff where a={a} order by id;')
            for b in ['a', 'ab', 'long', 'z']:
                compare(f"select id from diff where a={a} and b='{b}' order by id;")
        for f in [-6.0, -2.25, 0.0, 0.25, 3.5, 6.0]:
            compare(f'select id from diff where f={f} order by id;')
        compare('select id from diff where a is null order by id;')
        for day in [1, 7, 28]:
            compare(f"select id from diff where d='2024-03-{day:02d}' order by id;")
        for sql in ["update diff set b='changed' where a=2;", 'update diff set a=4 where a=-3;',
                    'update diff set a=null where a=7;', "update diff set d='2024-02-29' where a=-1;",
                    'delete from diff where a=0;', 'delete from diff where a=4;',
                    'delete from diff where a=-7;']:
            q(sql)
            oracle.execute(sql)
        for a in range(-8, 9):
            compare(f'select id,b from diff where a={a} order by id;')
        compare("select id from diff where d='2024-02-29' order by id;")
        before_restart = oracle.execute('select id,a,b,f,d from diff order by id').fetchall()
        oracle.close()

        if server.mode == 'mvcc':
            q('begin;')
            q('insert into unique_table values(10,10,10);')
            q('rollback;')
            q('insert into unique_table values(10,10,10);')
            q('begin;')
            q('delete from unique_table where id=10;')
            q('insert into unique_table values(10,11,11);')
            q('rollback;')
            q('select col1 from unique_table where id=10;', [(10,)])
            q('begin;')
            q('update unique_table set id=11 where id=10;')
            q('rollback;')
            q('select col1 from unique_table where id=10;', [(10,)])
            q('insert into unique_table values(10,12,12);', 'FAILURE')
            other = server.connect()
            q('begin;')
            q('insert into unique_table values(30,30,30);')
            q('insert into unique_table values(30,31,31);', 'FAILURE', client=other)
            q('rollback;')
            q('insert into unique_table values(30,31,31);', client=other)
            other.close()
            server.clients.remove(other)

        q('create table phase2_checkpoint(id int);')
        server.stop()
        t.client = server.start()
        q('select id,a,b,f,d from diff order by id;', before_restart)
        q('select id from diff where a=4;', [])
        q('insert into unique_table values(1,20,20);', 'FAILURE')
        q("insert into composite values(10,1,'z',null);", 'FAILURE')
        q("select id from composite where b='x' order by id;", [(1,), (3,), (7,), (8,), (9,)])
        q('create unique index retry_index on duplicate_data(k);', 'FAILURE')
        # Dropping the table must recycle every composite/unique index resource.
        q('drop table composite;')
        q('create table composite(id int,a int,b char(8));')
        q('create unique index uq_ab on composite(a,b);')
        q("insert into composite values(1,1,'x');")
    finally:
        server.stop()


def legacy_check(binary, config, work, mode, report, legacy_binary, log):
    old = Server(legacy_binary, config, work, mode, log)
    q = Checks(old.start(), mode + '-legacy-write', report).check
    try:
        q('create table legacy(id int,k char(8),d date);')
        q('create index old_int on legacy(id);')
        q('create index old_char on legacy(k);')
        q("insert into legacy values(1,'old','2024-02-29');")
        q('create table phase2_checkpoint(id int);')
    finally:
        old.stop()
    new = Server(binary, config, work, mode, log)
    q = Checks(new.start(), mode + '-legacy-read', report).check
    try:
        q("select id from legacy where k='old';", [(1,)])
        q("insert into legacy values(2,'new','2024-03-01');")
        q('select k from legacy where id=2;', [('new',)])
        q('create unique index new_composite on legacy(k,d);')
        q("insert into legacy values(3,'old','2024-02-29');", 'FAILURE')
    finally:
        new.stop()


def crash_recovery(binary, config, work, report, log):
    server = Server(binary, config, work, 'mvcc', log)
    t = Checks(server.start(), 'mvcc-crash-recovery', report)
    q = t.check
    try:
        q('create table recovery(id int,a int,b char(8));')
        q('create unique index uq_ab on recovery(a,b);')
        q('create index ix_b on recovery(b,id);')
        q("insert into recovery values(1,1,'old'),(2,1,'other');")
        # Fail after a partial index build, leaving no file or active metadata.
        q('create unique index retry_a on recovery(a);', 'FAILURE')
        q('begin;')
        q("update recovery set b='pending' where id=1;")
        q("insert into recovery values(3,3,'pending');")
        other = server.connect()
        # A committed reader flushes WAL preceding its own commit record,
        # including the still-uncommitted writer's index/record modifications.
        q('select id from recovery order by id;', [(1,), (2,)], client=other)
        server.process.kill()
        server.process.wait(timeout=10)
        for client in server.clients:
            client.close()
        server.clients.clear()
        server.output.close()
        t.client = server.start()
        q('select id,b from recovery order by id;', [(1, 'old'), (2, 'other')])
        q("select id from recovery where b='pending';", [])
        q("insert into recovery values(3,3,'pending');")
        q("insert into recovery values(4,1,'old');", 'FAILURE')
        q('delete from recovery where id=2;')
        q('create unique index retry_a on recovery(a);')
        q('select id from recovery where a=1;', [(1,)])
    finally:
        server.stop()


def main():
    repo = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, default=repo / 'build_debug')
    parser.add_argument('--out', type=Path, default=Path('/tmp/miniob-phase2-results'))
    parser.add_argument('--legacy-binary', type=Path)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    config = args.out.resolve() / 'observer.ini'
    config.write_text('[LOG]\nLOG_FILE_NAME=observer.log\nLOG_FILE_LEVEL=2\nLOG_CONSOLE_LEVEL=1\n')
    checks, errors = [], []
    binary = args.build.resolve() / 'bin/observer'
    for mode in ['vacuous', 'mvcc']:
        try:
            with tempfile.TemporaryDirectory(prefix='mob-index-') as work:
                server = Server(binary, config, Path(work), mode, args.out.resolve() / (mode + '.log'))
                exercise(server, checks)
            if mode == 'mvcc':
                with tempfile.TemporaryDirectory(prefix='mob-crash-') as work:
                    crash_recovery(binary, config, Path(work), checks, args.out.resolve() / 'crash.log')
            if args.legacy_binary:
                with tempfile.TemporaryDirectory(prefix='mob-legacy-') as work:
                    legacy_check(binary, config, Path(work), mode, checks,
                                 args.legacy_binary.resolve(), args.out.resolve() / (mode + '-legacy.log'))
        except Exception as exc:
            errors.append({'mode': mode, 'error': repr(exc)})
            print(mode, repr(exc), flush=True)
    result = {'passed': not errors and all(c['passed'] for c in checks),
              'check_count': len(checks), 'errors': errors, 'checks': checks}
    (args.out / 'phase2_report.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps({k: result[k] for k in ['passed', 'check_count', 'errors']}, ensure_ascii=False))
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
