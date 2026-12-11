# Screen recorder plugin for Veyon (community add-on)

Adds a **Screen recording** function to [Veyon](https://veyon.io) Master: the screens of the
student computers are recorded to MP4 video files (H.264) on the teacher's computer.

This is an independent, free implementation (GPL-2.0-or-later) written as a normal Veyon plugin.
It is not affiliated with Veyon Solutions and contains no code of their commercial add-on. If
your budget ever allows it, buying the official add-on supports the development of Veyon and
gets you a signed, supported product.

**Status: early version (1.0.2), built for Veyon 4.11.7 for Windows (64 bit).** See
[What has been tested](#what-has-been-tested) for what has and has not been verified, and
[Changes](#changes) for what is new.

![Toolbar menu](docs/toolbar-menu.png)

## Installation (Windows, Veyon 4.11.7)

The plugin is only needed on the computer(s) running **Veyon Master** (teacher). Nothing has to
be installed or changed on the student computers.

1. **Check the Veyon version** (the *About* button at the bottom right of Veyon Master, or Veyon
   Configurator → *Help → About*). It must be exactly **4.11.7** – Veyon refuses to load plugins
   built for any other version.
2. **Close Veyon Master.**
3. **Copy the plugin:** copy `screenrecorder.dll` into `C:\Program Files\Veyon\plugins\`
   (Windows asks for administrator permission). Alternatively right-click `install.cmd` and
   choose *Run as administrator*.
4. **Add FFmpeg** (the free program which encodes the videos): download a Windows build of
   FFmpeg which includes the H.264 encoder libx264 (the builds linked from
   <https://ffmpeg.org/download.html> for Windows, e.g. the "essentials" build from gyan.dev,
   do), and copy the file `ffmpeg.exe` from its `bin` folder into `C:\Program Files\Veyon\`.
   - If `ffmpeg.exe` lies next to `install.cmd`, the script copies it for you.
   - Instead of copying it you can also set the path to `ffmpeg.exe` in Veyon Configurator
     (page *Screen recorder*), or have it in the `PATH`.
5. Start Veyon Master – the toolbar has a new **Screen recording** button.

To update the plugin later, the Veyon Service has to be stopped while the file is replaced, as it
keeps all plugins loaded (administrator command prompt in `C:\Program Files\Veyon`):
`veyon-cli service stop`, copy the file, `veyon-cli service start`.

To uninstall, delete `C:\Program Files\Veyon\plugins\screenrecorder.dll` (and `ffmpeg.exe`).

## Usage

- **Toolbar button → Start recording** records all computers currently shown in the monitoring
  view (like all other toolbar functions of Veyon). Computers which are not connected are
  skipped and reported.
- To record only some computers, select them, **right-click → Screen recording → Start
  recording**. *Stop recording* in that menu stops only the selected ones.
- While recordings are running, the toolbar button turns red and shows **Recording (N)**.
- **Stop recording** finishes the video files and then tells you which files have been written
  (names and sizes) - or why nothing has been recorded for a computer. *Show Details* in that
  message lists everything the plugin knows (folder, FFmpeg program, files, errors), which is
  what to send along when asking for help. Closing Veyon Master finishes the videos as well.
  Like every toolbar function, the toolbar button only acts on the computers currently shown.
  If recordings are still running for other computers (e.g. hidden by the search field or
  from a room you have switched off since), the message tells you so and offers
  **Stop all recordings**.
- **Open recordings folder** opens the folder with the videos. By default this is the folder
  `Veyon` inside your *Videos* folder. There is one file per computer, named
  `<computer>_<user>_<date>_<time>.mp4` (the user name is left out if nobody is logged on;
  if two computers have the same name, `_2`, `_3`, ... is appended).

![Recording started](docs/recording-started.png)

*(The screenshots were taken with the Linux test setup – on Windows only the folder names differ.)*

Good to know:

- Using other Veyon functions (demo, lock, remote view, ...) does not stop a recording.
- If a computer disconnects during a recording (switched off, network problem), the video
  shows its last picture for a few seconds. After about 10 seconds the video file is finished;
  as soon as the computer is back, the recording continues automatically in a new file
  (`..._part2.mp4`, `..._part3.mp4`, ...). The same happens if the teacher computer goes to
  sleep during a recording.
- If a computer changes its screen resolution, the recording continues in a new file as well.
- The videos are written continuously in a format which stays playable even if the teacher
  computer crashes or loses power – at most the last few seconds are lost.
- If recording fails for a computer (e.g. disk full), a message tells you which and why.
- A recording uses its own, additional connection to the student computer. If your Veyon setup
  notifies students about connections, or asks them for permission on every access (access
  control rules), they will see that again when a recording starts.

## Settings

Veyon Configurator → **Screen recorder**:

![Configurator page](docs/configurator-page.png)

| Setting | Default | Configuration key |
|---|---|---|
| Directory for recordings | `%VIDEOS%\Veyon` (the folder *Veyon* in your *Videos* folder) | `ScreenRecorder/OutputDirectory` |
| Frame rate (1–30 frames per second) | 5 | `ScreenRecorder/FrameRate` |
| Maximum video width (larger screens are scaled down, 0 = never) | 1920 | `ScreenRecorder/MaximumVideoWidth` |
| FFmpeg program file (empty = search in the Veyon folder and `PATH`) | empty | `ScreenRecorder/FfmpegPath` |
| Encoder arguments (only visible with *View → Advanced*) | `-c:v libx264 -preset veryfast -crf 26 -bf 0` | `ScreenRecorder/EncoderArguments` |

The settings can also be changed on the command line, e.g.
`veyon-cli config set ScreenRecorder/FrameRate 10`. The directory may be a network share; the
usual Veyon variables such as `%VIDEOS%`, `%HOME%` and `%HOSTNAME%` work.

### If Veyon Master is started as a different user

Veyon Master is sometimes run with another account than the one logged on to Windows – for
example via *Run as administrator* with the user name and password of an administrator. For
Windows, "Videos" then means the Videos folder of that administrator, which the person in front
of the computer cannot open (Windows Explorer says "Location is not available").

The plugin therefore finds out who is logged on to the desktop and uses the personal folders of
**that** user for `%VIDEOS%`, `%DOCUMENTS%`, `%DESKTOP%`, `%PICTURES%`, `%DOWNLOADS%`, `%HOME%`
and `%PROFILE%`. With the default setting the videos end up in the Videos folder of the
logged-on user, no matter which account runs Veyon Master.

- If the account running Veyon Master is not allowed to write to the folders of the logged-on
  user, the plugin uses the public videos folder instead (`C:\Users\Public\Videos\Veyon`)
  and says so. Note that all users of the computer can open that folder.
- If that is not possible either, the folders of the account running Veyon Master are used and
  a note tells you.
- A fixed directory (e.g. `D:\Recordings`) is always used exactly as configured – make sure
  both accounts can access it.

In *Encoder arguments*, a lower `-crf` value gives better quality and bigger files (sensible
range about 20–30). Any other FFmpeg video encoder options can be used there as well.

The recording function can be hidden from individual teachers like any other Veyon feature
(Veyon Configurator → *Master* → *Features*).

## How it works and what it costs

- Everything happens on the teacher's computer. For every recorded computer the plugin opens an
  additional Veyon connection (same quality as *Remote view*), and hands the pictures to one
  FFmpeg process which compresses them.
- Pictures are only transferred and processed when the screen content changes, so quiet screens
  cost very little. The video always runs in real time.
- **CPU:** one H.264 encoder per recorded computer runs on the teacher's computer. Recording a
  whole class of Full HD screens is real work – try it with your hardware before relying on it,
  and lower the frame rate or the maximum video width if the computer struggles. If FFmpeg
  cannot keep up, pictures are skipped (the video stays in sync, it just gets less smooth).
- **Disk space:** depends entirely on what happens on the screens. In my tests with nearly
  static 1280×720 desktops a recording needed roughly 20–40 MB per hour and computer; video
  playback or animations on a student screen need many times that.
- **Network:** comparable to having *Remote view* open for every recorded computer, limited to
  the configured frame rate.

## Limitations of this first version

- **No audio** – Veyon only transfers the screen.
- Recording only runs while Veyon Master is running; there are no scheduled or automatic
  recordings, and no pause function.
- The recording shows what Veyon shows: all monitors of a student computer side by side.
- The plugin is tied to the exact Veyon version (4.11.7). After updating Veyon the button will
  be gone until the plugin has been rebuilt for the new version, see [BUILDING.md](BUILDING.md).
- The DLL is not code-signed, so an antivirus program may ask about it.
- The user interface is English only.

## What has been tested

I could not run a real Windows computer while developing this, so please treat it as a first
version to try out. What has been verified:

- The DLL was built with MinGW-w64 against the files of the official
  `veyon-4.11.7.0-win64-setup.exe` and uses only functions those files provide.
- The **official Windows programs** of Veyon 4.11.7 (Veyon Master, Veyon Configurator,
  `veyon-cli`), run under Wine on Linux, load the DLL and show the button, the menus and the
  settings page. Recordings were started and stopped from there for one and for three
  computers at once (toolbar and right-click menu, with and without a search filter,
  *Stop all recordings*), including closing Veyon Master during a recording; all videos were
  complete and in real time.
- In that Windows test the encoder program was a stand-in which forwarded the data to a Linux
  FFmpeg. **A real Windows `ffmpeg.exe` has not been run**, and neither has real Windows 11.
- A Linux build of Veyon 4.11.7 with the same plugin source was tested end to end with a real
  FFmpeg 6.1 (including a student computer disconnecting and returning, two computers with
  the same name, a missing or unusable FFmpeg, and a hanging or crashing FFmpeg).
- The student side was a Veyon Server without the plugin, on Linux – not the Windows service.
- Not tested: the teacher computer going to sleep during a recording, long recordings of a
  whole class on real hardware, and Veyon's access control prompts on the student side.
- Feedback from a real Windows 11 computer: Veyon Master 4.11.7 loads the plugin, shows the
  button and writes video files. Veyon Master was run with an administrator account there, so the videos
  ended up in the administrator's Videos folder, which the logged-on user could not open.
  Version 1.0.2 uses the folders of the logged-on user instead (see *Settings*).
- How 1.0.2 was tested: the code reading another user's folders from the Windows registry ran
  under Wine against a made-up second user; the decision logic (folder of the logged-on user →
  public folder → own folder) ran in the Linux build with a simulated second user; the
  Windows build was re-tested under Wine for the normal case (same user). **Not tested:** a
  real Windows computer on which Veyon Master is run as a different user – in particular
  whether Windows reports the logged-on user as expected there, and domain accounts.

If something does not work on your computers, the message shown by the plugin and the log file
of Veyon Master (`%TEMP%\VeyonMaster.log`; set the log level to *Debug* in Veyon Configurator →
*General* for details) are the places to look.

## Troubleshooting

| Problem | What to check |
|---|---|
| Windows says "Location is not available" when the recordings folder is opened, or the videos are in the folder of another user (e.g. the administrator) | Veyon Master is run with a different account than the one logged on to Windows. Version 1.0.2 and later save to the folders of the logged-on user in this case, see *Settings*. If it still happens: *Stop recording* → *Show Details* shows which account runs Veyon Master, who is logged on and where the files are. As a workaround set a fixed directory both accounts can open (e.g. `C:\Users\Public\Videos\Veyon`) in Veyon Configurator → *Screen recorder*. |
| "The directory for recordings cannot be used" | The plugin could not create the folder or a file in it; the message contains the reason. Folders such as *Videos* and *Documents* can be protected by security software ("Controlled folder access" in Windows Security → *Virus & threat protection* → *Ransomware protection*): allow `veyon-master.exe` and `ffmpeg.exe` there or choose a different directory. |
| No *Screen recording* button | Is the DLL in `C:\Program Files\Veyon\plugins`? Is Veyon exactly version 4.11.7? Run `veyon-cli plugin list` in the Veyon folder – it must list `ScreenRecorder`. Is the feature disabled in Veyon Configurator → *Master*? |
| "The FFmpeg program ... could not be found" | Copy `ffmpeg.exe` into `C:\Program Files\Veyon\` or set its path in Veyon Configurator → *Screen recorder*. |
| "Screen recording has failed for ..." | The message contains the reason reported by FFmpeg, e.g. an encoder which your FFmpeg build does not include (use a build with libx264) or a full disk. |
| Videos are jerky / teacher computer is slow | Lower the frame rate and the maximum video width, record fewer computers at once. |
| The file cannot be replaced when updating | Close Veyon Master and stop the Veyon Service first (see Installation). |

## Changes

**1.0.2**

- If Veyon Master is run with a different account than the one logged on to Windows (e.g.
  *Run as administrator* with an administrator account), the videos are now saved to the
  Videos folder of the logged-on user instead of the folder of that other account, which the
  logged-on user cannot open. If that folder cannot be written, the public videos folder is
  used. See *Settings*.
- *Show Details* names the account running Veyon Master and the logged-on user.

**1.0.1**

- After *Stop recording* the plugin waits until the video files are finished and lists the
  files which really exist, with their sizes. Computers for which nothing was recorded are
  listed with the reason. *Show Details* contains the information needed for support.
- Before recording starts (and before the folder is opened) the plugin checks that the
  directory for recordings exists and that files can really be created in it. This also
  fixes folders which Windows marks as read-only (such as *Videos* itself) being rejected.
- Clearer messages when FFmpeg cannot write the video file, including a hint at security
  software protecting the folder.

**1.0.0** – first version.

## A word on privacy

Recording what students do on their screens is personal data in most jurisdictions. Please make
sure recording is covered by the rules of your school or organisation, that the people affected
know about it, and that the video files are stored and deleted accordingly.

## Source code and license

The complete source code is in `plugins/screenrecorder` in the Veyon source tree. It is free
software under the GNU General Public License version 2 or (at your option) any later version,
see [LICENSE](LICENSE). How to build it – also for other Veyon versions – is described in
[BUILDING.md](BUILDING.md).
