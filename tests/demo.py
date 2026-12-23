from system_test import Client, server
import sys
import tempfile
import time

if not __debug__:
    sys.exit("Demo requires enabled assertions. Unset PYTHONOPTIMIZE.")

with tempfile.TemporaryDirectory() as root:
    config = [sys.argv[1], root, '--aof', 'durable', '--keys', '2']
    with server(*config, expect_kill=True) as (port, process):
        c = Client(port)
        for command in ['MSET a 10 b 20','GET a','SET c hello','MGET a b c',
                        'INCR a','EXPIRE c 1','REWRITEAOF']:
            print(command, '=>', c(*command.split()), flush=True)
        time.sleep(1.1)
        assert c('GET','c') is None
        print('c expired. Killing this temporary server.')
        process.kill()
        process.wait()
        c.close()
    with server(*config) as (port,_):
        c = Client(port)
        state = c('MGET','a','b','c')
        print('After recovery',state)
        assert state == [b'11', None, None]
        print(c('INFO').decode())
        c.close()
