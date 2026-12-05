# PlayLink Server for OBS Studio

PlayLink Server is a native OBS input source with its own SRT receive and media decode loop. It does not create, wrap, or expose OBS's FFmpeg media source, and it does not require VLC.

## What it does

- Registers a dedicated OBS source named **PlayLink Server**.
- Reads the private SRT endpoint from the packaged module configuration.
- Opens the SRT transport through FFmpeg's SRT protocol support.
- Demuxes the incoming stream and decodes video and audio directly.
- Sends decoded video frames and audio samples to libobs using its native source output APIs.
- Retries the connection after transport failures.
- Keeps the real connection address and stream ID out of the source properties UI.

## Use

1. Install the plugin and restart OBS Studio.
2. Add **PlayLink Server** from the Sources list, or use **Docks → PlayLink Server**.
3. Press **استقبال البث** in the dock to add the source to the current scene and start the receiver.
4. Press **إيقاف البث** to stop the receiver.

The sender must be configured as an SRT listener and send a stream format supported by the FFmpeg build used by OBS.

## Build

GitHub Actions builds Windows x64, macOS Universal, and Ubuntu x86_64 packages. The build links directly against the FFmpeg libraries and headers supplied by the OBS dependency environment.

## Runtime requirements

- OBS Studio with compatible FFmpeg 6.1 libraries.
- FFmpeg built with SRT protocol support.
- Network access to the configured SRT listener.

This plugin uses FFmpeg libraries as an independent receiver/decoder engine. It does not depend on the VLC application or the OBS ffmpeg_source input plugin.
