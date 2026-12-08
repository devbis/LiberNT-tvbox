@echo off
rem Desktop-session agent for tools/remote/agent.sh. Install in the all-users Startup folder:
rem   C:\ProgramData\Microsoft\Windows\Start Menu\Programs\Startup
rem It runs C:\Windows\Temp\agent_cmd.bat when it appears, writes agent_out.txt and then agent_done.txt.
title MaliAgent
:loop
if exist C:\Windows\Temp\agent_cmd.bat (
    call C:\Windows\Temp\agent_cmd.bat > C:\Windows\Temp\agent_out.txt 2>&1
    del C:\Windows\Temp\agent_cmd.bat
    echo done> C:\Windows\Temp\agent_done.txt
)
ping -n 2 127.0.0.1 > nul
goto loop
