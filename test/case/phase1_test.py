#!/usr/bin/env python3
"""DATE/UPDATE regression, SQLite differential checks and MVCC rollback.

Run from any directory: python test/case/phase1_test.py --out /tmp/phase1-results
Requires an already compiled build_debug/bin/observer. Expected results come
from explicit assertions, Python datetime and an independent SQLite database.
"""
import argparse
import datetime
import json
from pathlib import Path
import random
import signal
import socket
import sqlite3
import subprocess
import tempfile
import time


class Server:
    def __init__(self, binary, config, work, mode, log):
        self.binary, self.config, self.work, self.mode, self.log = binary, config, work, mode, log
        self.address = str(work / 'miniob.sock')
        self.clients = []

    def start(self):
        self.output = self.log.open('ab')
        self.process = subprocess.Popen([str(self.binary), '-f', str(self.config), '-s', self.address,
                                         '-t', self.mode, '-d'], cwd=self.work,
                                        stdout=self.output, stderr=self.output)
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            if self.process.poll() is not None:
                raise RuntimeError(f'observer exited at startup: {self.process.returncode}')
            try:
                return self.connect()
            except OSError:
                time.sleep(0.1)
        raise RuntimeError('observer startup timed out')

    def connect(self):
        client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        client.settimeout(15)
        try:
            client.connect(self.address)
        except OSError:
            client.close()
            raise
        self.clients.append(client)
        return client

    def stop(self):
        for client in self.clients:
            client.close()
        self.clients.clear()
        if self.process.poll() is None:
            self.process.send_signal(signal.SIGTERM)
            try:
                self.process.wait(timeout=20)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
                raise RuntimeError('observer failed to stop')
        self.output.close()
        if self.process.returncode != 0:
            raise RuntimeError(f'observer exited: {self.process.returncode}')


def query(client, sql):
    client.sendall(sql.encode() + b'\0')
    data = bytearray()
    while b'\0' not in data:
        chunk = client.recv(65536)
        if not chunk:
            raise RuntimeError('server disconnected: ' + sql)
        data.extend(chunk)
    return data.split(b'\0', 1)[0].decode().strip()


def exercise(server, report):
    client = server.start()
    oracle = sqlite3.connect(':memory:')

    def check(sql, expected, connection=None):
        raw = query(connection or client, sql)
        if isinstance(expected, str):
            actual, wanted = raw, expected
        else:
            actual = [[v.strip() for v in row.split('|')] for row in raw.splitlines()[1:]]
            wanted = [['NULL' if v is None else str(v) for v in row] for row in expected]
        passed = actual == wanted and (isinstance(expected, str) or raw != 'FAILURE')
        report.append({'mode': server.mode, 'sql': sql, 'passed': passed, 'expected': wanted, 'actual': actual})
        if not passed:
            raise AssertionError(f'{server.mode}: {sql}\nexpected {wanted!r}\nactual {raw!r}')

    def mutation(sql):
        check(sql, 'SUCCESS')
        oracle.execute(sql)

    def same_rows():
        sql = 'select id,d,n,label from changes order by id;'
        check(sql, oracle.execute(sql).fetchall())

    try:
        mutation('create table changes(id int not null, d date nullable, n int not null, label char(16));')
        for column in ['id', 'd', 'n']:
            check(f'create index changes_{column} on changes({column});', 'SUCCESS')
        mutation("insert into changes values(1,'2020-01-02',5,'long label'),(2,'2000-02-29',5,'second'),(3,null,7,'third');")
        check("select id from changes where d='2020-1-2';", [[1]])
        check("select id from changes where '2020-1-2'=d;", [[1]])
        check("select id from changes where d>'2000-2-29' order by id;", [[1]])
        check('select min(d),max(d),count(d) from changes;', [['2000-02-29','2020-01-02',2]])
        check('select id from changes order by d,id;', [[3],[2],[1]])
        check('select d,count(*) from changes group by d order by d;', [[None,1],['2000-02-29',1],['2020-01-02',1]])
        for bad in ['1900-2-29','2019-2-29','2020-4-31','2020-13-1','2020-1-0','2020-1-1x','0000-1-1']:
            check(f"insert into changes values(9,'{bad}',1,'bad');", 'FAILURE')
            check(f"update changes set d='{bad}';", 'FAILURE')
            check(f"select * from changes where d='{bad}';", 'FAILURE')
        same_rows()
        check("insert into changes values(8,'2020-1-1',1,'ok'),(9,'2019-2-29',2,'bad');", 'FAILURE')
        same_rows()
        mutation('update changes set n=8 where n=5;')
        check('select id from changes where n=5;', [])
        check('select id from changes where n=8 order by id;', [[1],[2]])
        mutation("update changes set label='x' where id=1;")
        mutation('update changes set d=null where id=1;')
        check("select id from changes where d='2020-1-2';", [])
        check('select id from changes where d is null order by id;', [[1],[3]])
        mutation("update changes set d='2024-02-29' where d is null;")
        check("select id from changes where d='2024-2-29' order by id;", [[1],[3]])
        mutation('update changes set id=4 where id=3;')
        check('select id from changes where id=3;', [])
        check('select id from changes where id=4;', [[4]])
        for sql in ["update missing set n=1;", "update changes set missing=1;",
                    'update changes set n=1 where missing=1;', "update changes set n='bad';",
                    'update changes set n=null;', 'update changes set d=20200101;',
                    "update changes set d='2019-2-29' where id<0;",
                    "update changes set n=1 where d='2019-2-29';"]:
            check(sql, 'FAILURE')
        mutation('update changes set n=9 where id<0;')
        mutation('update changes set n=-5 where id=2;')
        same_rows()
        check('create table numeric_update(id int, v float);', 'SUCCESS')
        check('insert into numeric_update values(1,2.5);', 'SUCCESS')
        check('update numeric_update set v=-3.5;', 'SUCCESS')
        check('select v from numeric_update;', [[-3.5]])
        check('drop table numeric_update;', 'SUCCESS')
        check('create table wide(a int nullable,b int nullable,c int nullable,e int nullable,f int nullable,g int nullable,h int nullable,i int nullable,j int nullable,k date nullable);', 'SUCCESS')
        check('insert into wide values(null,null,null,null,null,null,null,null,null,null);', 'SUCCESS')
        check("update wide set k='2020-1-1';", 'SUCCESS')
        check('update wide set a=7;', 'SUCCESS')
        check('select a,b,j,k from wide;', [[7,None,None,'2020-01-01']])
        check('update wide set k=null;', 'SUCCESS')
        check('select a,b,j,k from wide;', [[7,None,None,None]])
        check('drop table wide;', 'SUCCESS')
        check('create table date_input(id int,d date,s char(16));', 'SUCCESS')
        check("insert into date_input values(1,'2020-1-1','2020-1-1'),(2,'2020-1-1','invalid');", 'SUCCESS')
        check('update date_input set id=9 where d=s;', 'FAILURE')
        check('select id from date_input order by id;', [[1],[2]])
        check('drop table date_input;', 'SUCCESS')
        check('create table packed(c char(3),d date);', 'SUCCESS')
        check("insert into packed values('abc','2020-1-1');", 'SUCCESS')
        check('create index packed_d on packed(d);', 'SUCCESS')
        check("update packed set d='2021-1-1' where d='2020-1-1';", 'SUCCESS')
        check('select c,d from packed;', [['abc','2021-01-01']])
        check('drop table packed;', 'SUCCESS')

        # A fixed seed and SQLite provide an independent oracle for many
        # combinations of predicates, repeated keys, NULLs and shortened text.
        rng = random.Random(901)
        for i in range(60):
            column = rng.choice(['d', 'n', 'label'])
            condition = f'id>={rng.randrange(1,6)}' if i % 2 else f'n={rng.randrange(3,10)}'
            if column == 'd':
                value = 'null' if i % 5 == 0 else "'" + (datetime.date(1999,1,1) + datetime.timedelta(days=rng.randrange(10000))).isoformat() + "'"
            elif column == 'n':
                value = str(rng.randrange(3,10))
            else:
                value = "'" + 'z' * rng.randrange(1,12) + "'"
            mutation(f'update changes set {column}={value} where {condition};')
            same_rows()

        # A session requesting chunks still falls back to row mode for ROW
        # tables; UPDATE also falls back when the CBO has no implementation.
        check('create table dates_vec(id int, d date);', 'SUCCESS')
        check("insert into dates_vec values(1,'2020-1-1'),(2,'2021-1-1');", 'SUCCESS')
        check("set execution_mode='chunk_iterator';", 'SUCCESS')
        check("select id,d from dates_vec where d>'2020-6-1';", [[2,'2021-01-01']])
        check("update dates_vec set d='2022-1-1' where id=1;", 'SUCCESS')
        check("set execution_mode='tuple_iterator';", 'SUCCESS')
        check("select d from dates_vec where id=1;", [['2022-01-01']])
        check('set use_cascade=1;', 'SUCCESS')
        check("update dates_vec set d='2023-1-1' where id=1;", 'SUCCESS')
        check("select d from dates_vec where id=1;", [['2023-01-01']])
        check('set use_cascade=0;', 'SUCCESS')

        if server.mode == 'mvcc':
            other = server.connect()
            check('begin;', 'SUCCESS')
            check("insert into changes values(50,'2020-1-1',3,'new');", 'SUCCESS')
            check('update changes set n=4 where id=50;', 'SUCCESS')
            check("update changes set d='2021-1-1' where id=50;", 'SUCCESS')
            check('select count(*) from changes where id=50;', [[1]])
            check('select count(*) from changes where id=50;', [[0]], other)
            check('rollback;', 'SUCCESS')
            check('select count(*) from changes where id=50;', [[0]])
            check("select count(*) from changes where d='2021-1-1';", [[0]])
            old = oracle.execute('select n from changes where id=1;').fetchone()[0]
            check('begin;', 'SUCCESS')
            check('update changes set n=123 where id=1;', 'SUCCESS')
            check('select n from changes where id=1;', [[123]])
            check('select n from changes where id=1;', [[old]], other)
            check('begin;', 'SUCCESS', other)
            check('update changes set n=456 where id=1;', 'FAILURE', other)
            check('rollback;', 'SUCCESS', other)
            check('rollback;', 'SUCCESS')
            same_rows()
            check('begin;', 'SUCCESS')
            check('update changes set n=123 where id=1;', 'SUCCESS')
            check('commit;', 'SUCCESS')
            oracle.execute('update changes set n=123 where id=1;')
            check('select n from changes where id=1;', [[123]], other)
            check('begin;', 'SUCCESS')
            check("insert into changes values(99,'2020-1-1',3,'keep');", 'SUCCESS')
            check("update changes set d='2019-2-29';", 'FAILURE')
            check('select count(*) from changes where id=99;', [[1]])
            check('rollback;', 'SUCCESS')
            same_rows()

        before = oracle.execute('select id,d,n,label from changes order by id;').fetchall()
        server.stop()
        client = server.start()
        check('select id,d,n,label from changes order by id;', before)
        check('select n from changes where id=1;', [[before[0][2]]])
        check('drop table dates_vec;', 'SUCCESS')
        check('drop table changes;', 'SUCCESS')
        check('show tables;', [])
    finally:
        server.stop()
        oracle.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    repo = Path(__file__).resolve().parents[2]
    parser.add_argument('--build', type=Path, default=repo / 'build_debug')
    parser.add_argument('--out', type=Path, default=Path('/tmp/miniob-phase1-results'))
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    config = args.out.resolve() / 'observer.ini'
    config.write_text('[LOG]\nLOG_FILE_NAME=observer.log\nLOG_FILE_LEVEL=2\nLOG_CONSOLE_LEVEL=1\n')
    checks, errors = [], []
    for mode in ['vacuous', 'mvcc']:
        with tempfile.TemporaryDirectory(prefix='mob-phase1-') as work:
            (args.out.resolve() / (mode + '.log')).write_text('')
            server = Server(args.build.resolve() / 'bin/observer', config, Path(work), mode,
                            args.out.resolve() / (mode + '.log'))
            try:
                exercise(server, checks)
            except Exception as exc:
                errors.append({'mode': mode, 'error': repr(exc)})
                print(mode, repr(exc), flush=True)
    result = {'passed': not errors and all(c['passed'] for c in checks),
              'check_count': len(checks), 'errors': errors, 'checks': checks}
    (args.out / 'phase1_report.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps({k: result[k] for k in ['passed', 'check_count', 'errors']}, ensure_ascii=False))
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
