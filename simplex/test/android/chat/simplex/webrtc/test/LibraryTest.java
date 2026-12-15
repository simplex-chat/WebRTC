package chat.simplex.webrtc.test;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Context;
import android.os.Bundle;
import android.util.Log;
import chat.simplex.common.platform.WebRTCNative;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Collections;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import org.webrtc.DataChannel;
import org.webrtc.Environment;
import org.webrtc.IceCandidate;
import org.webrtc.MediaConstraints;
import org.webrtc.MediaStream;
import org.webrtc.PeerConnection;
import org.webrtc.PeerConnectionFactory;
import org.webrtc.SdpObserver;
import org.webrtc.SessionDescription;
import org.webrtc.SoftwareVideoDecoderFactory;
import org.webrtc.SoftwareVideoEncoderFactory;
import org.webrtc.audio.JavaAudioDeviceModule;

public final class LibraryTest extends Instrumentation {
  private static final String POLICY = "{\"hostCandidates\":\"private\",\"udp\":\"private\"}";
  private static final String MESSAGE = "hello";

  @Override
  public void onCreate(Bundle arguments) {
    start();
  }

  @Override
  public void onStart() {
    Bundle results = new Bundle();
    try {
      run(getTargetContext());
      results.putString(REPORT_KEY_STREAMRESULT, "passed\n");
      finish(Activity.RESULT_OK, results);
    } catch (Throwable e) {
      results.putString(REPORT_KEY_STREAMRESULT, Log.getStackTraceString(e));
      finish(Activity.RESULT_CANCELED, results);
    }
  }

  private static void run(Context context) throws InterruptedException {
    PeerConnectionFactory.initialize(
        PeerConnectionFactory.InitializationOptions.builder(context)
            .setNativeLibraryName("webrtc-simplex")
            .createInitializationOptions());
    check(WebRTCNative.init(0, "libabsent.so") == -2, "init with an absent library");
    check(
        WebRTCNative.init(0, "libwebrtc-simplex.so") == -3,
        "init with a library without the core's functions");

    JavaAudioDeviceModule audioDeviceModule =
        JavaAudioDeviceModule.builder(context).createAudioDeviceModule();
    PeerConnectionFactory factory;
    try (Environment environment = Environment.builder().build()) {
      factory =
          WebRTCNative.createPeerConnectionFactory(
              POLICY,
              audioDeviceModule.getNative(environment.ref()),
              new SoftwareVideoEncoderFactory(),
              new SoftwareVideoDecoderFactory());
    }
    check(factory != null, "factory with the network policy");

    Peer offerer = new Peer(factory);
    Peer answerer = new Peer(factory);
    answerer.accept(offerer.describe(true));
    offerer.accept(answerer.describe(false));
    await(offerer.open, "data channel of the offerer");
    await(answerer.open, "data channel of the answerer");
    check(
        offerer.channel.send(
            new DataChannel.Buffer(
                ByteBuffer.wrap(MESSAGE.getBytes(StandardCharsets.UTF_8)), false)),
        "send");
    await(answerer.received, "message");
    check(MESSAGE.equals(answerer.message), "message text");

    offerer.dispose();
    answerer.dispose();
    factory.dispose();
    audioDeviceModule.release();
  }

  private static void check(boolean condition, String step) {
    if (!condition) {
      throw new AssertionError(step);
    }
  }

  private static void await(CountDownLatch latch, String step) throws InterruptedException {
    check(latch.await(30, TimeUnit.SECONDS), step + " timed out");
  }

  private static final class Peer implements PeerConnection.Observer, DataChannel.Observer {
    private final CountDownLatch gathered = new CountDownLatch(1);
    private final CountDownLatch open = new CountDownLatch(1);
    private final CountDownLatch received = new CountDownLatch(1);
    private final PeerConnection connection;
    private final DataChannel channel;
    private volatile String message;

    Peer(PeerConnectionFactory factory) {
      connection =
          factory.createPeerConnection(
              new PeerConnection.RTCConfiguration(Collections.emptyList()), this);
      DataChannel.Init init = new DataChannel.Init();
      init.negotiated = true;
      init.id = 0;
      channel = connection.createDataChannel("sx", init);
      channel.registerObserver(this);
    }

    SessionDescription describe(boolean offer) throws InterruptedException {
      Sdp created = new Sdp();
      if (offer) {
        connection.createOffer(created, new MediaConstraints());
      } else {
        connection.createAnswer(created, new MediaConstraints());
      }
      created.await("create description");
      Sdp set = new Sdp();
      connection.setLocalDescription(set, created.description);
      set.await("set local description");
      await(gathered, "ICE gathering");
      return connection.getLocalDescription();
    }

    void accept(SessionDescription description) throws InterruptedException {
      Sdp set = new Sdp();
      connection.setRemoteDescription(set, description);
      set.await("set remote description");
    }

    void dispose() {
      channel.dispose();
      connection.dispose();
    }

    @Override
    public void onIceGatheringChange(PeerConnection.IceGatheringState state) {
      if (state == PeerConnection.IceGatheringState.COMPLETE) {
        gathered.countDown();
      }
    }

    @Override
    public void onStateChange() {
      if (channel.state() == DataChannel.State.OPEN) {
        open.countDown();
      }
    }

    @Override
    public void onMessage(DataChannel.Buffer buffer) {
      byte[] bytes = new byte[buffer.data.remaining()];
      buffer.data.get(bytes);
      message = new String(bytes, StandardCharsets.UTF_8);
      received.countDown();
    }

    @Override
    public void onSignalingChange(PeerConnection.SignalingState state) {}

    @Override
    public void onIceConnectionChange(PeerConnection.IceConnectionState state) {}

    @Override
    public void onIceConnectionReceivingChange(boolean receiving) {}

    @Override
    public void onIceCandidate(IceCandidate candidate) {}

    @Override
    public void onIceCandidatesRemoved(IceCandidate[] candidates) {}

    @Override
    public void onAddStream(MediaStream stream) {}

    @Override
    public void onRemoveStream(MediaStream stream) {}

    @Override
    public void onDataChannel(DataChannel dataChannel) {}

    @Override
    public void onRenegotiationNeeded() {}

    @Override
    public void onBufferedAmountChange(long previousAmount) {}
  }

  private static final class Sdp implements SdpObserver {
    private final CountDownLatch done = new CountDownLatch(1);
    private volatile SessionDescription description;
    private volatile String error;

    void await(String step) throws InterruptedException {
      LibraryTest.await(done, step);
      check(error == null, step + ": " + error);
    }

    @Override
    public void onCreateSuccess(SessionDescription description) {
      this.description = description;
      done.countDown();
    }

    @Override
    public void onSetSuccess() {
      done.countDown();
    }

    @Override
    public void onCreateFailure(String error) {
      this.error = error;
      done.countDown();
    }

    @Override
    public void onSetFailure(String error) {
      this.error = error;
      done.countDown();
    }
  }
}
