"""Patch only the isolated menu libdvdread; preserve ordinary stream/file inputs."""
from pathlib import Path

def patch(source: Path):
    target = source / 'src/dvd_input.c'
    text = target.read_text()
    if 'charming_proxy_try' in text:
        raise ValueError('Use a fresh, locked DVD source tree')
    text = text.replace('struct dvd_input_s {', 'struct dvd_input_s {\n  int charming_proxy;\n  uint64_t charming_position;', 1)
    marker = 'static dvd_input_t dvd_input_New('
    at = text.index(marker)
    text = text[:at] + '#include "dvd_proxy_input.h"\n\n' + text[at:]
    start = text.index('static dvd_input_t file_open(')
    at = text.index('  /* Open the device */', start)
    text = text[:at] + '  int proxy = charming_proxy_try(dev, target);\n  if (proxy > 0) return dev;\n  if (proxy < 0) { free(dev); return NULL; }\n\n' + text[at:]
    for name, line in [('file_seek', '  if (dev->charming_proxy) return charming_proxy_seek(dev, blocks);\n'), ('file_read', '  if (dev->charming_proxy) return charming_proxy_read(dev, buffer, blocks);\n')]:
        start = text.index('static int '+name+'('); at=text.index('{', start)+1
        text=text[:at]+'\n'+line+text[at:]
    target.write_text(text)
    (source/'src/dvd_proxy_input.h').write_bytes((Path(__file__).parent/'native/dvd_proxy_input.h').read_bytes())
