"""[voice] in gridlink's config.toml, with the rest of that file (the key, the bus, what may be measured)."""
import os
from gridlink.config import Config as GridConfig, MODELS


class Config(GridConfig):
    def __init__(s):
        GridConfig.__init__(s)
        s.voice_port = 'auto'; s.brain = 'auto'; s.voice_model = MODELS['sonnet']
        s.hear = 'moonshine'; s.speak = 'en_US-ryan-medium'; s.volume = 1.0
        s.models = os.path.expanduser('~/gridlink/voice-models')
        s.desk_file = os.path.expanduser('~/gridlink/phone.json')
        s.greeting = 'Hello, this is Claude.'
        s.bench = True

    def apply(s, d):
        GridConfig.apply(s, d)
        v = d.get('voice', {})
        s.voice_port = v.get('port', s.voice_port); s.brain = str(v.get('brain', s.brain)).lower()
        if s.brain not in ('auto', 'api', 'plan'): raise SystemExit('[voice] brain must be auto, api or plan, not %r' % v['brain'])
        m = v.get('model', 'sonnet'); s.voice_model = MODELS.get(m, m)
        s.hear = v.get('hear', s.hear); s.speak = v.get('speak', s.speak); s.volume = float(v.get('volume', s.volume))
        if not 0.05 <= s.volume <= 2: raise SystemExit('[voice] volume must be from 0.05 to 2, not %r' % v['volume'])
        if 'models' in v: s.models = os.path.expanduser(v['models'])
        s.greeting = v.get('greeting', s.greeting)
        s.bench = v.get('bench', s.bench)
        if not isinstance(s.bench, bool): raise SystemExit('[voice] bench must be true or false, not %r' % v['bench'])
