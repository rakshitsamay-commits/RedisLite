import concurrent.futures as cf
import contextlib
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading
import time


def frame(*args):
    chunks = [b'*%d\r\n' % len(args)]
    for a in args:
        data = a if isinstance(a, bytes) else str(a).encode()
        chunks.extend([b'$%d\r\n' % len(data), data, b'\r\n'])
    return b''.join(chunks)


class Client:
    def __init__(self, port):
        self.sock = socket.create_connection(('127.0.0.1', port), 20)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.stream = self.sock.makefile('rb')

    def read(self):
        line = self.stream.readline()
        if not line.endswith(b'\r\n'):
            raise EOFError(line)
        tag, body = line[:1], line[1:-2]
        if tag == b'$':
            if body == b'-1':
                return None
            payload = self.stream.read(int(body)+2)
            if len(payload) != int(body)+2 or not payload.endswith(b'\r\n'):
                raise EOFError('short bulk reply')
            return payload[:-2]
        if tag == b'*':
            return [self.read() for _ in range(int(body))]
        if tag == b':':
            return int(body)
        if tag == b'-':
            raise ValueError(body)
        if tag != b'+':
            raise ValueError('unknown reply type')
        return body

    def __call__(self, *args):
        self.sock.sendall(frame(*args))
        return self.read()

    def info(self):
        return dict(line.split(':', 1) for line in self('INFO').decode().splitlines())

    def close(self):
        self.stream.close()
        self.sock.close()


@contextlib.contextmanager
def server(exe, root, *options, expect_kill=False):
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        port = s.getsockname()[1]
    stop = Path(root)/'stop'
    stop.unlink(missing_ok=True)
    p = subprocess.Popen([exe, '--port', str(port), '--dir', root, '--stop-file', stop, *options])
    try:
        for _ in range(200):
            if p.poll() is not None:
                raise RuntimeError('startup failed')
            try:
                with socket.create_connection(('127.0.0.1', port), .1):
                    break
            except OSError:
                time.sleep(.02)
        else:
            raise TimeoutError()
        yield port, p
        if expect_kill:
            if p.poll() in (None, 0):
                raise RuntimeError('expected abnormal termination')
        elif p.poll() is not None:
            raise RuntimeError(f'server exited unexpectedly with {p.returncode}')
    finally:
        if p.poll() is None:
            try:
                stop.touch()
                if p.wait(15) != 0:
                    raise RuntimeError(f'unclean shutdown with {p.returncode}')
            finally:
                if p.poll() is None:
                    p.kill()
                    p.wait()


def integration(exe, root):
    with server(exe, root, '--keys', '4', '--workers', '1') as (port, _):
        c = Client(port)
        value = b'a b\r\n\x00'
        f = frame('SET', 'x', value)
        for part in (f[:3], f[3:-2], f[-2:] + frame('get','x') + frame('ping')):
            c.sock.sendall(part)
            time.sleep(.02)
        assert [c.read() for _ in range(3)] == [b'OK', value, b'PONG']
        other = Client(port)
        other.sock.sendall(b'*2\r\n$')
        other.close()
        c('mset','a',1,'b',2,'c',3)
        for k in 'xabc':
            c('expire', k, 1)
        c('persist','a')
        c('expire','b',30)
        c('del','c')
        c('set','c','fresh')
        time.sleep(1.15)
        assert c('mget','x','a','b','c') == [None,b'1',b'2',b'fresh']
        assert c.info()['expired']=='1'
        c('get','a')
        c('set','d',4)
        c('set','e',5)
        assert c('get','b') is None and c.info()['evictions']=='1'
        assert c('quit') == b'OK' and not c.stream.read(1)
        c.close()
        path = Path(exe).with_name('client'+Path(exe).suffix)
        r = subprocess.run([path,'127.0.0.1',str(port)],input='SET sample "hello world"\nGET sample\nQUIT\n',text=True,capture_output=True,check=True)
        assert 'hello world' in r.stdout
        bad=Client(port)
        bad.sock.sendall(b'not RESP')
        assert bad.stream.readline().startswith(b'-ERR')
        bad.close()


def recovery(exe, root):
    args=(exe,root,'--aof','durable','--keys','3')
    path=Path(root)/'store.aof'
    with server(*args, expect_kill=True) as (port,p):
        c=Client(port)
        c('mset','old',1,'deleted',2,'ttl',3)
        c('set','new',4)
        c('del','deleted')
        c('expire','ttl',1)
        c('incr','new')
        p.kill()
        p.wait()
        c.close()
    time.sleep(1.12)
    with path.open('ab') as f:
        f.write(b'partial')
    Path(str(path)+'.tmp').write_bytes(b'interrupted')
    with server(*args) as (port,_):
        c=Client(port)
        assert c('mget','old','deleted','ttl','new') == [None,None,None,b'5']
        assert c('rewriteaof')==b'OK'
        c('set','tail','abc')
        c.close()
    data=path.read_bytes()
    path.write_bytes(data[:-1])
    with server(*args) as (port,_):
        c=Client(port)
        assert c('get','new')==b'5' and c('get','tail') is None
        c.close()
    data=bytearray(path.read_bytes())
    data[-1]^=1
    path.write_bytes(data)
    refused = subprocess.run([exe,'--dir',root,'--aof','durable'],timeout=5,capture_output=True)
    assert refused.returncode != 0 and b'AOF I/O or integrity failure' in refused.stderr
    assert path.read_bytes() == data


def stress(exe, root):
    with server(exe,root,'--keys','128','--aof','periodic') as (port,_):
        barrier=threading.Barrier(100,timeout=30)

        def increment(i):
            c=Client(port)
            barrier.wait()
            for _ in range(10):
                c.sock.sendall(frame('INCR','counter')*100)
                assert all(c.read()>0 for _ in range(100))
            c.close()

        def mix(i):
            c=Client(port)
            for j in range(100):
                key=(i*97+j)%400
                c.sock.sendall(frame('set',key,j)+frame('expire',key,1)+frame('get',key)+frame('decr','balance')+frame('del',(key+31)%400))
                for _ in range(5):
                    c.read()
            c.close()

        with cf.ThreadPoolExecutor(100) as pool:
            list(pool.map(increment,range(100)))
            c=Client(port)
            assert c('get','counter')==b'100000'
            print('100 x 1000 = 100000')
            def decrement(_):
                peer = Client(port)
                peer.sock.sendall(frame('DECR','down')*100)
                for _ in range(100):
                    assert peer.read() < 0
                peer.close()
            list(pool.map(decrement,range(20)))
            assert c('get','down')==b'-2000'
            list(pool.map(mix,range(20)))
            assert c('dbsize')<=128 and int(c.info()['evictions'])>0
            c('set','sentinel','end')
            c('expire','sentinel',1)
            c('set','survivor','ok')
            time.sleep(1.1)
            assert c('get','sentinel') is None
            c.close()
    with server(exe,root,'--aof','periodic') as (port,_):
        c=Client(port)
        assert c('get','sentinel') is None
        assert c('get','survivor')==b'ok'
        c.close()


if __name__=='__main__':
    if not __debug__:
        sys.exit("Tests require enabled assertions. Unset PYTHONOPTIMIZE.")
    with tempfile.TemporaryDirectory() as root:
        globals()[sys.argv[2]](sys.argv[1], root)
