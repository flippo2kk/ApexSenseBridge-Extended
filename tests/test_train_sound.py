"""End-to-end check with the bundled network, without changing user data."""
import math
import struct
import subprocess
import sys
import tempfile
import wave
from pathlib import Path


def check(engine):
    model = Path(__file__).resolve().parents[1] / "data/haptic-sound-model.asbe"
    original = model.read_bytes()
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        clips = []
        for i, freq in enumerate((1400, 1500, 1450, 80, 90, 85)):
            clip = folder / f"пример {i}.wav"
            rate = 44100 if i % 2 else 48000
            with wave.open(str(clip), "wb") as out:
                out.setparams((1, 2, rate, 0, "NONE", ""))
                out.writeframes(b"".join(struct.pack("<h", int(12000 * math.sin(t * freq * math.tau / rate)))
                                         for t in range(rate // 3)))
            clips.append(("+" if i < 3 else "-") + str(clip))

        def fit(source, dest, files, target="step", success=True):
            result = subprocess.run([engine, "train-sound", target], capture_output=True,
                                    input=("\n".join([str(source), str(dest), *files]) + "\n").encode(),
                                    timeout=60)
            assert (result.returncode == 0) == success, (result.stderr, result.stdout)
            if success:
                kind, before, after = result.stdout.split()
                assert float(after) < float(before)
                assert kind == (b"validation" if len(files) == 6 else b"training")
            else:
                assert not dest.exists()

        trained = folder / "test.asbe"
        fit(model, trained, clips)
        result = trained.read_bytes()
        hidden, outputs = struct.unpack_from("<II", original, 16)
        step = struct.unpack_from("<I", original, 36 + 4 * 4)[0]
        bias = len(original) - outputs * 4
        row = bias - (outputs - step) * hidden * 4
        assert original[:row] == result[:row]
        assert original[row:row+4*hidden] != result[row:row+4*hidden]
        assert original[row+4*hidden:bias+step*4] == result[row+4*hidden:bias+step*4]
        assert original[bias+step*4+4:] == result[bias+step*4+4:]
        fit(trained, folder / "next.asbe", clips[2:4], "shot")
        # Each water update must keep the original network and earlier heads.
        source = trained
        stride = (hidden + 1) * 4
        for slot, target in enumerate(("waterentry", "swim", "dive", "underwater", "surface", "waves", "whistle")):
            dest = folder / (target + ".asbe")
            fit(source, dest, clips, target)
            data = dest.read_bytes()
            assert data[:len(result)] == result
            assert data[len(result):len(result)+4] == b"WTR1"
            assert struct.unpack_from("<I", data, len(result)+4)[0] == (1 << (slot+1)) - 1
            start = len(result) + 8
            offset = start + stride * slot
            assert data[start:offset] == source.read_bytes()[start:offset]
            assert any(data[offset:offset+stride]) and not any(data[offset+stride:])
            source = dest
        legacy = folder / "updated-shot.asbe"
        fit(source, legacy, clips, "shot")
        assert legacy.read_bytes()[len(result):] == data[len(result):]
        refit = folder / "updated-dive.asbe"
        fit(legacy, refit, clips, "dive")
        assert refit.read_bytes()[:start+stride*2] == legacy.read_bytes()[:start+stride*2]
        assert refit.read_bytes()[start+stride*3:] == legacy.read_bytes()[start+stride*3:]
        bad = folder / "refused.asbe"
        broken = folder / "broken.asbe"
        broken.write_bytes(data[:-1])
        fit(broken, bad, clips, "swim", success=False)
        fit(model, bad, clips[:2], success=False)
        fit(model, bad, [clips[0], "-" + clips[0][1:]], success=False)
        fit(model, bad, ["+" + str(trained), clips[-1]], success=False)
        fit(model, bad, clips, "unknown", success=False)
        assert original == model.read_bytes()


if __name__ == "__main__":
    check(sys.argv[1])
