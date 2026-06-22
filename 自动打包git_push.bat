@echo off
cls

echo ==================================================
echo       GitHub Private Repository Auto Push Script
echo ==================================================
echo.

if not exist ".git" (
    echo [1/4] Initializing Git local repository...
    git init
    echo.
) else (
    echo [*] Git repository already exists, skipping initialization.
    echo.
)

echo [2/4] Adding files to staging area...
git add .
echo.

set commit_msg=Update %date% %time%
echo [3/4] Committing code...
git commit -m "%commit_msg%"
echo.

git branch -M main

git remote -v >nul 2>&1
if %errorlevel% neq 0 (
    echo --------------------------------------------------
    echo Notice: Current project is NOT linked to a remote GitHub repository!
    set /p repo_url="Please enter your GitHub repository URL (e.g., https://github.com/xxx/xxx.git): "
    
    if "%repo_url%"=="" (
        echo [Error] Repository URL cannot be empty. Exiting...
        pause
        exit
    )
    
    git remote add origin %repo_url%
    echo Successfully linked to remote repository!
    echo --------------------------------------------------
)

echo.
echo [4/4] Pushing to GitHub main branch...
echo --------------------------------------------------
git push -u origin main
echo --------------------------------------------------

echo.
echo ==================================================
echo  Success! Code upload process completed.
echo ==================================================
echo.
pause