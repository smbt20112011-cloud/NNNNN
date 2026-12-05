# PlayLink Server for OBS Studio

PlayLink Server is a private SRT receiver that uses the VLC Video Source already provided by OBS when VLC is installed.

## What it does

- Provides a **PlayLink Server** control dock with start and stop controls.
- Reads the private SRT endpoint from the packaged module configuration.
- Uses OBS's `vlc_source` input and VLC's SRT transport support for playback.
- Places the VLC input inside a private nested scene so the connection URL and stream ID are not exposed in the visible source properties.
- Keeps the real connection details out of the dock and OBS log messages.

## Use

1. Install the plugin and restart OBS Studio.
2. Confirm that **VLC Video Source** is available in OBS. OBS and VLC must have matching architectures (64-bit OBS requires 64-bit VLC).
3. Open **Docks → PlayLink Server**.
4. Press **استقبال البث** to add the private receiver scene to the current scene and start receiving.
5. Press **إيقاف البث** to stop the VLC receiver.

The sender must be configured as an SRT listener. VLC's SRT support depends on the VLC build installed on the computer.

## Build

GitHub Actions builds Windows x64, macOS Universal, and Ubuntu x86_64 packages. The plugin no longer links directly against FFmpeg; it uses OBS's registered VLC Video Source at runtime.

## Runtime requirements

- OBS Studio with the VLC Video Source plugin available.
- VLC installed with the same architecture as OBS.
- A VLC build with SRT protocol support.
- Network access to the configured SRT listener.
