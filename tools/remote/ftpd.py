#!/usr/bin/env python3
# Minimal anonymous FTP server (read-only + STOR) for pushing files to the LiberNT box.
import socket,threading,os,sys
root=os.path.abspath(sys.argv[1]);port=int(sys.argv[2]) if len(sys.argv)>2 else 2121
def serve(c,addr):
    f=c.makefile('rwb',buffering=0);dsock=None;act=None
    def send(s):c.sendall((s+'\r\n').encode())
    send('220 ready')
    while True:
        l=f.readline()
        if not l:break
        l=l.decode(errors='replace').strip();cmd,_,arg=l.partition(' ');cmd=cmd.upper()
        if cmd=='USER':send('331 ok')
        elif cmd=='PASS':send('230 ok')
        elif cmd=='SYST':send('215 UNIX Type: L8')
        elif cmd in('TYPE','MODE','STRU','CWD','NOOP'):send('200 ok')
        elif cmd=='PWD':send('257 "/"')
        elif cmd=='PASV':
            if dsock:dsock.close()
            dsock=socket.socket();dsock.bind(('',0));dsock.listen(1);p=dsock.getsockname()[1]
            ip=c.getsockname()[0].replace('.',',');send('227 Entering Passive Mode (%s,%d,%d)'%(ip,p>>8,p&255))
        elif cmd=='PORT':
            a=arg.split(',');act=('.'.join(a[:4]),int(a[4])*256+int(a[5]));send('200 ok')
        elif cmd in('RETR','STOR','LIST','NLST'):
            p=os.path.join(root,os.path.basename(arg))
            if cmd=='RETR' and not os.path.exists(p):
                send('550 no such file');continue
            send('150 go')
            if act:d=socket.create_connection(act);act=None
            else:d,_=dsock.accept()
            p=os.path.join(root,os.path.basename(arg))
            if cmd=='RETR':d.sendall(open(p,'rb').read())
            elif cmd=='STOR':
                with open(p,'wb') as o:
                    while True:
                        b=d.recv(65536)
                        if not b:break
                        o.write(b)
            else:d.sendall(''.join(x+'\r\n' for x in os.listdir(root)).encode())
            d.close();send('226 done')
        elif cmd=='QUIT':send('221 bye');break
        else:send('502 no')
    c.close()
s=socket.socket();s.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1);s.bind(('',port));s.listen(5)
while True:
    c,a=s.accept();threading.Thread(target=serve,args=(c,a),daemon=True).start()
