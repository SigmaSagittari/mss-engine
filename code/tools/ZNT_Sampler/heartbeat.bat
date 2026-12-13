@echo off
setlocal
title ZNT Sampler - Heartbeat
echo Checking MatPool ZNT sampler...
ssh -T -o ConnectTimeout=10 -o ServerAliveInterval=10 -o ServerAliveCountMax=2 -p 28615 root@hz-t3.matpool.com "cd /mnt/znt-202612160000 || exit 1; test -r run.log || { echo 'Missing run.log'; exit 1; }; date; stat -c 'Log updated: %%y' run.log; grep '^Heartbeat ' run.log | tail -1; grep '^Saved [0-9]' run.log | tail -1; if grep -q '^Saved successfully:' run.log; then tail -1 run.log; exit 0; fi; for pid in $(pgrep -x sampler); do if test /proc/$pid/cwd -ef .; then if test -e STOP; then echo 'Stop requested'; else echo 'Running'; fi; ps -p $pid -o pid,nlwp,pcpu,rss,etime; exit 0; fi; done; echo 'Sampler not running. Completion unconfirmed.'; tail -3 run.log; exit 2"
set "status=%errorlevel%"
if not "%status%"=="0" echo Check returned code %status%.
pause
exit /b %status%
