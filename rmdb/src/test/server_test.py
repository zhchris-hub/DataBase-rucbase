#!/usr/bin/env python3
"""启动真实服务端，检查连接、事务边界和崩溃后的SQL结果。"""
import concurrent.futures
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
import unittest

SERVER = Path(sys.argv.pop(1)).resolve()


class Client:
    def __init__(self, port):
        self.socket = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.pending = b""

    def response(self):
        while b"\0" not in self.pending:
            block = self.socket.recv(65536)
            if not block:
                raise RuntimeError("Server closed the connection")
            self.pending += block
        reply, self.pending = self.pending.split(b"\0", 1)
        return reply.decode()

    def sql(self, statement):
        self.socket.sendall(statement.encode() + b"\0")
        return self.response()

    def close(self):
        self.socket.close()


class ServerHarness(unittest.TestCase):
    mvcc = False

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="rmdb-server-")
        self.database = Path(self.directory.name) / "db"
        self.clients = []
        self.process = None
        self.log = open(Path(self.directory.name) / "server.log", "w+")
        self.start()

    def start(self):
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            self.port = probe.getsockname()[1]
        arguments = [str(SERVER), "--port", str(self.port), str(self.database)]
        if self.mvcc:
            arguments.append("--mvcc")
        self.process = subprocess.Popen(arguments, cwd=self.directory.name, stdout=self.log, stderr=self.log)
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if self.process.poll() is not None:
                self.fail("Server failed to start: " + self.server_log())
            try:
                self.client = self.connect()
                return
            except OSError:
                time.sleep(0.025)
        self.fail("Server startup timed out: " + self.server_log())

    def connect(self):
        client = Client(self.port)
        self.clients.append(client)
        return client

    def server_log(self):
        self.log.flush()
        self.log.seek(0)
        return self.log.read()[-8000:]

    def stop(self, crash=False):
        if self.process and self.process.poll() is None:
            if crash:
                self.process.kill()
            else:
                self.process.terminate()
            try:
                self.process.wait(timeout=10)
                if not crash:
                    self.assertEqual(self.process.returncode, 0, self.server_log())
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=5)
                self.fail("Server shutdown timed out")
        for client in self.clients:
            client.close()
        self.clients.clear()

    def tearDown(self):
        self.stop()
        self.log.close()
        self.directory.cleanup()

    def ok(self, sql, client=None):
        result = (client or self.client).sql(sql)
        self.assertEqual(result, "", msg=sql + "\n" + result)

    def parse_rows(self, result):
        self.assertIn("Total record(s):", result, msg=result)
        rows = [[part.strip() for part in line.split("|")[1:-1]]
                for line in result.splitlines() if line.startswith("|")]
        return rows[1:]

    def rows(self, sql, client=None):
        return self.parse_rows((client or self.client).sql(sql))

    def items(self):
        self.ok("create table items (id int, value int);")
        self.ok("insert into items values (1, 10);")
        self.ok("insert into items values (2, 20);")
        self.ok("create index items(id);")


class ServerTest(ServerHarness):
    def test_aggregate_output_and_network_framing(self):
        self.ok("create table items (id int, amount float, label char(3));")
        self.assertEqual(self.rows("select count(*), sum(amount), avg(amount), min(id), max(id) from items;"),
                         [["0", "NULL", "NULL", "NULL", "NULL"]])
        self.ok("insert into items values (1, 1.5, 'aaa');")
        self.ok("insert into items values (2, 2.5, 'aaa');")
        self.ok("insert into items values (3, 4.0, 'bbb');")
        result = self.rows("select label, count(*) as n, sum(amount) as total from items group by label order by n desc;")
        self.assertEqual(result, [["aaa", "2", "4.000000"], ["bbb", "1", "4.000000"]])
        self.client.socket.sendall(b"select co")
        self.client.socket.sendall(b"unt(*) from items;\0select id from items where id=3;\0")
        self.assertEqual(self.parse_rows(self.client.response()), [["3"]])
        self.assertEqual(self.parse_rows(self.client.response()), [["3"]])

    def test_errors_roll_back_the_whole_transaction(self):
        self.items()
        self.ok("begin;")
        self.ok("insert into items values (3, 30);")
        self.assertIn("Duplicate", self.client.sql("insert into items values (1, 99);"))
        self.assertEqual(self.rows("select id from items order by id;"), [["1"], ["2"]])
        self.ok("begin;")
        self.ok("update items set id=5 where id=1;")
        self.assertIn("Invalid SQL", self.client.sql("select from;"))
        self.assertEqual(self.rows("select value from items where id=1;"), [["10"]])
        self.assertEqual(self.rows("select value from items where id=5;"), [])
        self.ok("begin;")
        self.ok("delete from items;")
        self.assertIn("not found", self.client.sql("select * from missing;"))
        self.assertEqual(self.rows("select count(*) from items;"), [["2"]])

    def test_disconnect_releases_locks_and_rolls_back(self):
        self.items()
        writer = self.connect()
        self.ok("begin;", writer)
        self.ok("update items set value=99 where id=1;", writer)
        self.ok("insert into items values (3, 30);", writer)
        writer.close()
        deadline = time.monotonic() + 5
        while True:
            reply = self.client.sql("select value from items where id=1;")
            if reply != "abort\n":
                break
            self.assertLess(time.monotonic(), deadline, "Disconnected transaction kept its locks")
            time.sleep(0.01)
        self.assertEqual(self.parse_rows(reply), [["10"]])
        self.assertEqual(self.rows("select id from items order by id;"), [["1"], ["2"]])

    def test_two_phase_locks_and_ddl_boundary(self):
        self.items()
        second = self.connect()
        self.ok("begin;")
        self.assertEqual(self.rows("select count(*) from items;"), [["2"]])
        self.ok("begin;", second)
        self.assertEqual(second.sql("insert into items values (3, 30);"), "abort\n")
        self.assertIn("active transactions", second.sql("create table blocked (id int);"))
        self.ok("commit;")
        self.ok("insert into items values (3, 30);", second)
        self.ok("create table allowed (id int);", second)
        self.ok("begin;")
        self.ok("update items set value=77 where id=1;")
        self.assertEqual(second.sql("select * from items;"), "abort\n")
        self.ok("rollback;")
        self.assertEqual(self.rows("select value from items where id=1;", second), [["10"]])

    def test_committed_rows_survive_kill_and_indexes_are_rebuilt(self):
        self.items()
        self.ok("begin;")
        self.ok("update items set id=9, value=99 where id=1;")
        self.ok("delete from items where id=2;")
        self.ok("insert into items values (3, 30);")
        self.stop(crash=True)
        (self.database / "items_id.idx").write_bytes(b"incomplete index")
        self.start()
        self.assertEqual(self.rows("select id, value from items order by id;"), [["1", "10"], ["2", "20"]])
        self.assertEqual(self.rows("select value from items where id=1;"), [["10"]])
        self.assertEqual(self.rows("select value from items where id=9;"), [])
        self.ok("insert into items values (3, 30);")
        self.stop(crash=True)
        self.start()
        self.assertEqual(self.rows("select count(*) from items;"), [["3"]])

    def test_ddl_checkpoint_does_not_replay_an_old_table(self):
        self.items()
        self.ok("drop table items;")
        self.ok("create table items (id int, value char(3));")
        self.ok("insert into items values (9, 'new');")
        self.ok("create index items(id);")
        self.stop(crash=True)
        self.start()
        self.assertEqual(self.rows("select * from items where id=9;"), [["9", "new"]])

    def test_parallel_connections_keep_independent_transactions(self):
        for number in range(4):
            self.ok(f"create table t{number} (id int, value char(3), n int);")
            self.ok(f"create index t{number}(id);")
        clients = [self.connect() for _ in range(4)]

        def work(number):
            client = clients[number]
            for value in range(30):
                self.ok(f"insert into t{number} values ({value}, 'abc', {value});", client)
            return self.rows(f"select count(*), sum(n) from t{number};", client)

        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as workers:
            results = list(workers.map(work, range(4)))
        self.assertEqual(results, [[["30", "435"]]] * 4)


class MvccServerTest(ServerHarness):
    mvcc = True

    def test_snapshot_keeps_old_rows_and_old_index_keys(self):
        self.items()
        writer = self.connect()
        self.ok("begin;")
        self.assertEqual(self.rows("select value from items where id=1;"), [["10"]])
        self.ok("begin;", writer)
        self.ok("update items set id=5, value=50 where id=1;", writer)
        self.ok("delete from items where id=2;", writer)
        self.ok("insert into items values (3, 30);", writer)
        self.assertEqual(self.rows("select id from items order by id;", writer), [["3"], ["5"]])
        self.assertEqual(self.rows("select id from items order by id;"), [["1"], ["2"]])
        self.ok("commit;", writer)
        self.assertEqual(self.rows("select value from items where id=1;"), [["10"]])
        self.assertEqual(self.rows("select count(*), sum(value) from items;"), [["2", "30"]])
        self.ok("commit;")
        self.assertEqual(self.rows("select id, value from items order by id;"), [["3", "30"], ["5", "50"]])

    def test_stale_writer_aborts_its_earlier_insert(self):
        self.items()
        writer = self.connect()
        self.ok("begin;")
        self.ok("update items set value=20 where id=1;", writer)
        self.ok("insert into items values (3, 30);")
        self.assertEqual(self.client.sql("update items set value=99 where id=1;"), "abort\n")
        self.assertEqual(self.rows("select id, value from items order by id;"), [["1", "20"], ["2", "20"]])

    def test_snapshot_mode_recovers_committed_state(self):
        self.items()
        self.ok("update items set value=55 where id=1;")
        self.ok("begin;")
        self.ok("delete from items where id=1;")
        self.stop(crash=True)
        self.start()
        self.assertEqual(self.rows("select value from items where id=1;"), [["55"]])


if __name__ == "__main__":
    unittest.main(verbosity=2)
