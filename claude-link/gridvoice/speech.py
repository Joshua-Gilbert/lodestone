"""Hearing and speaking: which engine does each is a setting, so another (a cloud service, say) is one more class.

    hearing    .text(samples at 16 kHz) -> str
    speaking   .say(text) -> samples at 8 kHz, float, peaks within +-1
"""
import os, sys, tarfile, urllib.request
import numpy as np

RELEASES = 'https://github.com/k2-fsa/sherpa-onnx/releases/download/'
VAD = 'asr-models/silero_vad.onnx'
HEAR = {
    'moonshine': 'asr-models/sherpa-onnx-moonshine-base-en-quantized-2026-02-27.tar.bz2',    # quick: the default
    'whisper-base': 'asr-models/sherpa-onnx-whisper-base.en.tar.bz2',
    'whisper-small': 'asr-models/sherpa-onnx-whisper-small.en.tar.bz2',                      # better, 4 times slower
}
VOICES = ['en_US-ryan-medium', 'en_US-joe-medium', 'en_US-lessac-medium', 'en_US-hfc_female-medium']


def voice_file(name): return 'tts-models/vits-piper-%s.tar.bz2' % name


def local(models, rel):
    base = os.path.basename(rel)
    return os.path.join(models, base[:-8] if base.endswith('.tar.bz2') else base)


def fetch(models, rel, log=print):
    """A model from sherpa-onnx's releases, unless it is here already."""
    dst = local(models, rel)
    if os.path.exists(dst): return dst
    os.makedirs(models, exist_ok=True)
    tmp = os.path.join(models, os.path.basename(rel) + '.part')
    log('downloading %s' % os.path.basename(rel))
    urllib.request.urlretrieve(RELEASES + rel, tmp)
    if rel.endswith('.tar.bz2'):
        with tarfile.open(tmp) as t: t.extractall(models, filter='data')
        os.unlink(tmp)
    else: os.replace(tmp, dst)
    return dst


def resample(x, a, b):
    """The whole of x, from a to b samples a second."""
    x = np.asarray(x, np.float32)
    n = int(len(x) * b / a)
    if not n: return np.zeros(0, np.float32)
    X = np.fft.rfft(x); m = min(len(X), n // 2 + 1)
    Y = np.zeros(n // 2 + 1, complex); Y[:m] = X[:m]
    return (np.fft.irfft(Y, n) * (n / len(x))).astype(np.float32)


class Doubler:
    """8 to 16 kHz as it comes, for the speech detector."""
    def __init__(s):
        k = np.arange(-15, 16)
        s.h = (np.sinc(k / 2) * np.hamming(31)).astype(np.float32); s.old = np.zeros(30, np.float32)

    def __call__(s, x):
        z = np.zeros(2 * len(x), np.float32); z[::2] = x
        z = np.concatenate([s.old, z]); s.old = z[-30:]
        return np.convolve(z, s.h, 'valid')


class Vad:
    """Feeds on 8 kHz audio; .talking now, and .take() gives what was said once it is over (16 kHz)."""
    def __init__(s, models, pause=0.65):
        import sherpa_onnx as so
        c = so.VadModelConfig()
        c.silero_vad.model = local(models, VAD); c.silero_vad.threshold = 0.5
        c.silero_vad.min_silence_duration = pause; c.silero_vad.min_speech_duration = 0.2
        c.silero_vad.max_speech_duration = 60; c.sample_rate = 16000
        s.v = so.VoiceActivityDetector(c, buffer_size_in_seconds=90); s.up = Doubler()

    @property
    def talking(s): return s.v.is_speech_detected()

    def feed(s, x): s.v.accept_waveform(s.up(x))

    def take(s):
        out = []
        while not s.v.empty(): out.append(np.array(s.v.front.samples, np.float32)); s.v.pop()
        return np.concatenate(out) if out else None

    def reset(s): s.v.reset(); s.up = Doubler()


class SherpaHear:
    def __init__(s, models, name):
        import sherpa_onnx as so
        d = local(models, HEAR[name]) + '/'
        if name == 'moonshine':
            s.r = so.OfflineRecognizer.from_moonshine_v2(encoder=d + 'encoder_model.ort', decoder=d + 'decoder_model_merged.ort',
                                                         tokens=d + 'tokens.txt', num_threads=3)
        else:
            w = name.split('-')[1] + '.en-'
            s.r = so.OfflineRecognizer.from_whisper(encoder=d + w + 'encoder.int8.onnx', decoder=d + w + 'decoder.int8.onnx',
                                                    tokens=d + w + 'tokens.txt', num_threads=3)

    def text(s, x):
        top = float(np.max(np.abs(x))) if len(x) else 0
        if top < 1e-4: return ''
        st = s.r.create_stream()
        pad = np.zeros(1600, np.float32)
        st.accept_waveform(16000, np.concatenate([pad, x * (0.7 / top), pad]).astype(np.float32))
        s.r.decode_stream(st)
        return st.result.text.strip()


class PiperSpeak:
    def __init__(s, models, voice, volume=0.5):
        import glob
        from piper import PiperVoice
        f = glob.glob(os.path.join(local(models, voice_file(voice)), '*.onnx'))
        if not f: raise OSError('no voice %s in %s' % (voice, models))
        s.v = PiperVoice.load(f[0]); s.volume = volume

    def say(s, text):
        c = list(s.v.synthesize(text))
        if not c: return np.zeros(0, np.float32)
        x = resample(np.concatenate([p.audio_float_array for p in c]), c[0].sample_rate, 8000)
        return to_line(x, s.volume)


def to_line(x, volume):
    """Evened out for the telephone: the same loudness each time, peaks bent over rather than cut."""
    loud = np.abs(x) > 0.02
    rms = float(np.sqrt(np.mean(x[loud] ** 2))) if loud.any() else 0
    if rms < 1e-4: return x
    return (np.tanh(x * (0.35 * volume / rms) * 1.1) * 0.95).astype(np.float32)


def engines(cfg):
    if cfg.hear not in HEAR: raise SystemExit('[voice] hear must be one of: %s' % ', '.join(HEAR))
    return SherpaHear(cfg.models, cfg.hear), PiperSpeak(cfg.models, cfg.speak, cfg.volume)


def setup(cfg, log=print):
    for rel in (VAD, HEAR[cfg.hear], voice_file(cfg.speak)): fetch(cfg.models, rel, log)
