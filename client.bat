@echo off
C:\msys64\msys2_shell.cmd -ucrt64 -c "cd '/c/PORTS a PC/Switch2/pokemonletsgo' && LARECOMP_COOP_MODE=client LARECOMP_COOP_IP=127.0.0.1 ./build/lasrecomp.exe extracted --play; exec bash"