"""Waits until a server just started is up, however busy this computer is."""
import socket
import time


def line(out, text, timeout=30):
    """out: the list its lines are gathered in."""
    end = time.time() + timeout
    while time.time() < end:
        if any(text in l for l in list(out)):
            time.sleep(0.1)
            return True
        time.sleep(0.05)
    return False


def port(n, timeout=30):
    """A server whose lines nobody reads: until something answers on its (web) port."""
    end = time.time() + timeout
    while time.time() < end:
        try:
            socket.create_connection(('127.0.0.1', n), timeout=1).close()
            return True
        except OSError:
            time.sleep(0.05)
    return False
