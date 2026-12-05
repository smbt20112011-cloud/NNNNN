# PlayLink Server for OBS Studio

PlayLink Server adds a control dock and a protected media input to OBS Studio.

## Use

1. Open the **PlayLink Server** dock from OBS docks.
2. Click **استقبال البث** (Start receiving).
3. PlayLink creates a **PlayLink Server** input in the current scene's Sources list. The input receives the configured SRT stream through OBS's installed VLC Video Source.
4. The input is intentionally protected: double-clicking it does not open VLC properties or expose the SRT URL, IP address, port, or stream ID.
5. Click **إيقاف البث** (Stop receiving) in the dock to remove the input and stop reception.

## Requirements

- OBS Studio with the VLC Video Source plugin available.
- VLC matching the architecture of OBS, with SRT protocol support.
- The private receiver configuration packaged with the plugin.
