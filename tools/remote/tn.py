# Runs commands on the LiberNT box via telnetd (empty user/password) and prints the output.
# Usage: H96_IP=1.2.3.4 tn.py 'cmd1' 'cmd2' ...
import socket,sys,time
import os
h=os.environ.get('H96_IP','192.168.70.46');cmds=sys.argv[1:]
s=socket.create_connection((h,23),5);s.settimeout(0.5)
def rd(t=3,quiet=1.0):
    b=b'';e=time.time()+t
    while time.time()<e:
        try:
            d=s.recv(65536)
            if not d:break
            b+=d;e=time.time()+quiet
        except socket.timeout:pass
    return b.decode('cp866','replace')
def until(tok,t=6):
    b='';e=time.time()+t
    while tok not in b and time.time()<e: b+=rd(1,0.3)
    return b
until('user:');s.send(b'\r\n');until('pass:');s.send(b'\r\n');until('>')
for c in cmds:
    s.send((c+'\r\n').encode());print(until('>',int(os.environ.get('TN_WAIT','15'))))
