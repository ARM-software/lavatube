"""Check the RAG trace's actual replay vectors, not just its captured prompt."""

import json
import math
import os
from pathlib import Path
import subprocess
import sys


def cosine(a, b):
    assert len(a) == len(b) == 256, "Unexpected embedding dimensions"
    assert all(math.isfinite(v) for v in a + b), "Nonfinite embedding"
    aa = sum(v * v for v in a)
    bb = sum(v * v for v in b)
    assert abs(aa - 1) < 0.001 and abs(bb - 1) < 0.001, "Unnormalized embedding"
    return sum(x * y for x, y in zip(a, b)) / math.sqrt(aa * bb)


def main():
    replay, trace = (str(Path(arg).resolve()) for arg in sys.argv[1:])
    results_dir = Path(trace + ".results")
    results_dir.mkdir(exist_ok=True)
    results_file = results_dir / "lavaresults.json"
    results_file.unlink(missing_ok=True)
    env = os.environ.copy()
    for name in ("LITERT_MODEL_PATH", "LITERT_EMBEDDING_MODEL_PATH"):
        if env.get(name):
            env[name] = str(Path(env[name]).resolve())
    subprocess.run([replay, trace], cwd=results_dir, env=env, check=True)
    result = json.loads(results_file.read_text())["litert_lm"]
    embeddings = result["embeddings"]
    assert len(embeddings) == 4, "Expected three documents and one query"
    for source in ("captured", "replayed"):
        assert all(e[source]["status"] == 0 for e in embeddings), (
            "Embedding failed"
        )
        vectors = [e[source]["values"] for e in embeddings]
        scores = [cosine(doc, vectors[3]) for doc in vectors[:3]]
        assert scores.index(max(scores)) == 1, f"Wrong {source} retrieval: {scores}"
        print(f"{source} retrieval similarities: {scores}")
        outputs = result["outputs"]
        assert len(outputs) == 1 and outputs[0][source]["status"] == 0
        response = json.loads(outputs[0][source]["text"])
        answer = "".join(
            part["text"] for part in response["content"] if part["type"] == "text"
        )
        assert "731942" in answer, f"Ungrounded answer: {answer}"
    for embedding in embeddings:
        similarity = cosine(
            embedding["captured"]["values"], embedding["replayed"]["values"]
        )
        assert similarity > 0.99, "Replay embedding drift"
    print("RAG replay retrieved the correct document and answered with its code.")


if __name__ == "__main__":
    main()
