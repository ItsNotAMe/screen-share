# ScreenShare 1.2.4

- **More accurate brightness and color.** Fixed washed-out previews and streams when sharing from an HDR display. SDR viewers keep more highlight detail and neutral grays.
- **HDR and SDR in the same room.** Compatible viewers can watch in HDR while others receive SDR. Each viewer can switch between HDR and SDR displays independently.
- **Lower CPU use for HDR playback.** ScreenShare uses hardware decoding on supported NVIDIA GPUs and can fall back to software decoding.
- **Smoother 4K startup.** Fixed a bandwidth estimate that could leave video choppy for the first several seconds on a fast connection.

For native HDR, update both ends to 1.2.4 and enable HDR in Windows on the sharing and viewing displays. The sender needs a compatible NVIDIA GPU with 10-bit AV1 encoding and a current driver. Older clients can continue watching in SDR.
