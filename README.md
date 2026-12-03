# NNNNN SRT Caller for OBS Studio

NNNNN adds a dock to OBS Studio for receiving an MPEG-TS stream over SRT. It uses OBS Studio's built-in FFmpeg media source and configures it as an SRT **Caller**.

## How to use

1. Install the plugin and restart OBS Studio.
2. Open **Docks → NNNNN SRT Caller**.
3. Enter the remote SRT listener address, for example `srt://192.0.2.10:9000`.
4. Set the desired latency in milliseconds (20–8000 ms).
5. Click **Start Caller**. The plugin configures the URL with `mode=caller`, converts latency to microseconds for FFmpeg, creates the OBS media source, and adds it to the current scene.
6. Use **Stop** to stop the input, **Reconnect** to restart it, or **Add to Scene** to add the source to the selected scene.

The sending side must be configured as an SRT **Listener** and send an MPEG-TS stream. Existing query parameters such as `streamid` are retained; the plugin controls the `mode` and `latency` parameters.

The source is named **NNNNN SRT Caller Feed** in OBS. The dock reports that it is connecting; the actual connection state and incoming video should be verified in OBS.

## Build

The project uses CMake and the OBS Studio plugin build dependencies. GitHub Actions supports:

- Windows x64
- macOS Universal (arm64 and x86_64)
- Ubuntu 24.04 x86_64

To start a build manually, open **Actions → Dispatch → Run workflow**, choose **build**, and run it on the `master` branch. Successful runs publish build artifacts that can be downloaded from the workflow run.

## Requirements and notes

- OBS Studio with the built-in FFmpeg media source available.
- The OBS/FFmpeg build must include SRT protocol support.
- The sender must be reachable over the network; allow the configured UDP port through firewalls.
- This plugin configures an existing OBS media source. It does not bundle a separate SRT implementation or transcoder.
