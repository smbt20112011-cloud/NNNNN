# PlayLink Server for OBS Studio

PlayLink Server is a dedicated OBS media source for receiving a private SRT feed.

## Use

1. Install the plugin and restart OBS Studio.
2. In the **Sources** panel, click **+** and select **PlayLink Server**.
3. The source reads its private SRT configuration internally and starts receiving through OBS's installed VLC Video Source.
4. No VLC properties, playlist, IP address, port, or stream ID are shown to the user.

The source is implemented as a native OBS input source with video and audio output. Its internal VLC receiver is managed as a child source and is not exposed as a separate source in the scene.

## Runtime requirements

- OBS Studio with the VLC Video Source plugin available.
- VLC with the same architecture as OBS.
- A VLC build with SRT protocol support.
- The packaged private receiver configuration.
