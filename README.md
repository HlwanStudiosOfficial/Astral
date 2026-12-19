# Astral
Port forwarder for PCs.

## Features
* Port forward locally on PC or Wi-Fi
* Log every connections
* Change Target IP
* Change Target Port
* Change Buffer Size
* Change Listen IP
* Summary after every session
* Save logs to astral.log

## Installation

1. Grab the latest Astral.exe from [releases](https://github.com/HlwanStudiosOfficial/Astral/releases).
2. Open Astral.exe if any prompts appear warning if it's unknown, click Run this file anyway.
3. Enjoy!

## Commands (assuming you don't have Astral in PATH)

Start a new session, skipping the main menu:

```.\astral.exe --start```

Change the config file:

```.\astral.exe --config <file path>```

## Adding Astral to PATH

Powershell:

``$dir = "C:\Point\to\your\folder\that\has\Astral"
$current = [Environment]::GetEnvironmentVariable("Path", "User")
if ($current -notlike "*$dir*") {
    [Environment]::SetEnvironmentVariable("Path", "$current;$dir", "User")
}``

Windows Command Prompt:

`setx PATH "%PATH%;C:\Point\to\your\folder\that\has\Astral"`

Git Bash/MSYS2/Cygwin:

`echo 'export PATH="$PATH:/c/Point\to\your\folder\that\has\Astral"' >> ~/.bash_profile
source ~/.bash_profile`
