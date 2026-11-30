#!/bin/bash
# Run a batch file in the interactive desktop session of the box through MaliAgent.bat (start it once on the desktop).
#   agent.sh <script.bat> [timeout-seconds]   prints the batch's output
# Env: H96_IP (default 192.168.70.46).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
script=$1; limit=${2:-120}
export H96_IP=${H96_IP:-192.168.70.46}
mac_ip=$(ipconfig getifaddr en0)
root=${TMPDIR:-/tmp}/h96ftp; mkdir -p "$root"
sed 's/$/\r/' "$script" | sed 's/\r\r$/\r/' > "$root/agent_cmd.tmp"
pgrep -f ftpd.py >/dev/null || (python3 -I "$here/ftpd.py" "$root" 21 >"$root/ftpd.log" 2>&1 &); sleep 1
python3 -I "$here/tn.py" 'cd /d C:\Windows\Temp' 'del agent_done.txt agent_out.txt agent_cmd.bat' \
	"(echo user a b& echo binary& echo get agent_cmd.tmp& echo quit)> ag.txt" "ftp -n $mac_ip < ag.txt" \
	'ren agent_cmd.tmp agent_cmd.bat' >/dev/null 2>&1
end=$((SECONDS + limit))
while [ $SECONDS -lt $end ]; do
	if TN_WAIT=8 python3 -I "$here/tn.py" 'if exist C:\Windows\Temp\agent_done.txt (echo AGENT_DONE) else (echo AGENT_WAIT)' 2>&1 | grep -q "^AGENT_DONE"; then
		TN_WAIT=20 python3 -I "$here/tn.py" 'type C:\Windows\Temp\agent_out.txt' 2>&1 | grep -vE '^type |^$|^C:\\Windows\\System32>'
		exit 0
	fi
	sleep 3
done
echo "agent did not finish within ${limit}s" >&2
exit 1
