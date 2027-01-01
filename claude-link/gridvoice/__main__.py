"""gridvoice: Claude answers 252 on GRIDLINE's telephone.

    python -m gridvoice --setup      fetch the speech models (once)
    python -m gridvoice              answer the phone
    python -m gridvoice --voices     a sample of each voice, as WAV files here
"""
import argparse, os, signal, sys, threading, time, wave
from .config import Config


def log(*a): print(time.strftime('%H:%M:%S'), *a, flush=True)


def main(argv=None):
    ap = argparse.ArgumentParser(prog='gridvoice', description='Talk to Claude on the telephone, through GRIDLINE.')
    ap.add_argument('--config'); ap.add_argument('--port', help='GRIDLINE\'s USB port (default: found by its USB chip)')
    ap.add_argument('--setup', action='store_true', help='fetch the speech models'); ap.add_argument('--voices', action='store_true')
    ap.add_argument('--brain', choices=['auto', 'api', 'plan'], help='an API key, or Claude Code on your plan')
    ap.add_argument('--model', help='opus, sonnet, haiku or a model id'); ap.add_argument('--speak', help='the voice')
    a = ap.parse_args(argv)
    cfg = Config().load(a.config)
    for w in cfg.warnings: log(w)
    if a.port: cfg.voice_port = a.port
    if a.brain: cfg.brain = a.brain
    if a.speak: cfg.speak = a.speak
    if a.model:
        from gridlink.config import MODELS
        cfg.voice_model = MODELS.get(a.model, a.model)
    if not cfg.api_key: cfg.api_key = os.environ.get('ANTHROPIC_API_KEY')
    if cfg.brain == 'api' and not cfg.api_key: sys.exit('brain = "api" needs a key: api_key_file, or ANTHROPIC_API_KEY')
    from . import speech
    if a.setup: speech.setup(cfg, log); log('ready: python -m gridvoice'); return
    if a.voices:
        import numpy as np
        for v in speech.VOICES:
            speech.fetch(cfg.models, speech.voice_file(v), log)
            x = speech.PiperSpeak(cfg.models, v, cfg.volume).say(
                "Hello, this is Claude. The oven has settled, and your five volt rail reads four point nine eight.")
            with wave.open('voice-%s.wav' % v, 'wb') as f:
                f.setnchannels(1); f.setsampwidth(2); f.setframerate(8000); f.writeframes((x * 32767).astype(np.int16).tobytes())
            log('voice-%s.wav' % v)
        return
    if not os.path.exists(speech.local(cfg.models, speech.VAD)): sys.exit('No speech models yet: run python -m gridvoice --setup')
    from .call import Phone
    from .port import Port
    log('loading the speech models')
    hear, speaker = speech.engines(cfg)
    speaker.say('Ready.')                           # (the first is slow)
    port = Port(cfg.voice_port, None, None, log)
    phone = Phone(cfg, port, hear, speaker, speech.Vad(cfg.models), log)
    how = cfg.brain if cfg.brain != 'auto' else 'api' if cfg.api_key else 'plan'
    log('Claude by %s, %s; dial 252' % ('the API' if how == 'api' else 'Claude Code', cfg.voice_model))
    signal.signal(signal.SIGTERM, lambda *x: (_ for _ in ()).throw(KeyboardInterrupt()))
    threading.Thread(target=port.run, daemon=True).start()
    try: phone.run()
    except KeyboardInterrupt: port.stop.set(); log('stopped')


if __name__ == '__main__': main()
