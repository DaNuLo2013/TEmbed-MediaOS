@echo off
pip install imageio-ffmpeg >nul 2>&1
python "%~dp0prepare_media.py" %*
