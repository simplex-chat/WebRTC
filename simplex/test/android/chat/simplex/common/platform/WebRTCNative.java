package chat.simplex.common.platform;

import org.webrtc.PeerConnectionFactory;
import org.webrtc.VideoDecoderFactory;
import org.webrtc.VideoEncoderFactory;

public final class WebRTCNative {
  public static native int init(long ctrl, String libraryName);

  public static native PeerConnectionFactory createPeerConnectionFactory(
      String policyJson,
      long audioDeviceModule,
      VideoEncoderFactory encoderFactory,
      VideoDecoderFactory decoderFactory);
}
