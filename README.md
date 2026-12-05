# PlayLink Server for OBS Studio

PlayLink Server adds a control dock and a protected media input to OBS Studio.

## Use

1. Open the **PlayLink Server** dock from OBS docks.
2. Click **استقبال البث** (Start receiving).
3. PlayLink creates a **PlayLink Server** input in the current scene's Sources list. It receives the configured SRT stream through OBS Studio's built-in FFmpeg Media Source.
4. The visible input is a protected PlayLink source. Double-clicking it does not open a media-properties window or expose the SRT URL, IP address, port, or stream ID.
5. Click **إيقاف البث** (Stop receiving) in the dock to remove the input and stop reception.

## Requirements

- OBS Studio with its built-in FFmpeg Media Source (`ffmpeg_source`).
- OBS's FFmpeg build must support the SRT protocol.
- The private receiver configuration packaged with the plugin.

VLC is not used or required.
