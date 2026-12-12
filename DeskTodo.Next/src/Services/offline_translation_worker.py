"""Local JSON-lines worker. No network, package manager or model downloads at runtime."""
import json
import re
import sys
from functools import lru_cache
from pathlib import Path

import ctranslate2
import sentencepiece

sys.stdin.reconfigure(encoding='utf-8')
sys.stdout.reconfigure(encoding='utf-8')

root = Path(sys.argv[1]).resolve()
models = {}
for path in root.rglob('metadata.json'):
    info = json.loads(path.read_text(encoding='utf-8-sig'))
    if (path.parent / 'model' / 'model.bin').is_file() and (path.parent / 'sentencepiece.model').is_file():
        models[(info['from_code'], info['to_code'])] = (path.parent, info)
@lru_cache(maxsize=2)
def load_model(source, target):
    pair = (source, target)
    if pair not in models:
        raise ValueError(f'未安装 {source} → {target} 离线模型，请先准备对应语言包。')
    folder, info = models[pair]
    return (
        ctranslate2.Translator(str(folder / 'model'), device='cpu', compute_type='int8', intra_threads=4),
        sentencepiece.SentencePieceProcessor(model_file=str(folder / 'sentencepiece.model')),
        info.get('target_prefix', ''),
    )

def translate(texts, source, target):
    translator, tokenizer, prefix = load_model(source, target)
    # Keep independent sequences and exact line breaks even when the model
    # sorts sequences by length internally. Bound the peak decoder batch size.
    documents = []
    sequences = []
    for text in texts:
        pieces = []
        for piece in re.split(r'(\r?\n+)', text):
            if not piece.strip():
                pieces.append(piece)
                continue
            start = len(sequences)
            for sentence in re.split(r'(?<=[.!?。！？])\s+(?=\S)', piece):
                encoded = tokenizer.encode(sentence, out_type=str)
                sequences.extend(encoded[i:i + 128] for i in range(0, len(encoded), 128))
            pieces.append(slice(start, len(sequences)))
        documents.append(pieces)
    results = translator.translate_batch(sequences, beam_size=4, length_penalty=0.2,
        replace_unknowns=True, max_decoding_length=512, max_batch_size=8,
        target_prefix=[[prefix]] * len(sequences) if prefix else None)
    decoded = [tokenizer.decode(item.hypotheses[0]).replace('▁', ' ').strip() for item in results]
    space = '' if target in ('zh', 'ja') else ' '
    return [''.join(piece if isinstance(piece, str) else space.join(decoded[piece])
                    for piece in pieces) for pieces in documents]

if len(sys.argv) == 4 and tuple(sys.argv[2:]) in models:
    load_model(*sys.argv[2:])

for line in sys.stdin:
    try:
        request = json.loads(line)
        # An older desktop process can still be running during an in-place update.
        batched = 'texts' in request
        texts = request['texts'] if batched else [request['text']]
        source, target = request['source'], request['target']
        if (source, target) in models:
            values = translate(texts, source, target)
        elif (source, 'en') in models and ('en', target) in models:
            values = translate(translate(texts, source, 'en'), 'en', target)
        else:
            raise ValueError(f'缺少 {source} → {target} 离线路径，请安装对应语言包或切换语言。')
        response = {'translations': values} if batched else {'text': values[0]}
        print(json.dumps(response, ensure_ascii=True), flush=True)
    except Exception as exc:
        print(json.dumps({'error': str(exc)}, ensure_ascii=True), flush=True)
