@echo off
rem objdump -h replacement for ESP-IDF's ldgen (see objdump_h.py)
python "%~dp0objdump_h.py" %*
