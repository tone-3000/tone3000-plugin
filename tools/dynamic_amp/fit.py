"""Learn dial-dependent changes to one A2 Lite amp and freeze a Dynamic Amp bank."""

import argparse
import itertools
import json
import math
import re
import tempfile
import warnings
from pathlib import Path

import soundfile as sf
import torch
import torch.nn.functional as F

DIALS = ("Gain", "Bass", "Mid", "Treble", "Presence", "Depth", "Master")
KERNELS = [6] * 14 + [15, 15] + [6] * 7
DILATIONS = [1, 3, 7, 17, 41, 101, 239] * 2 + [1, 13] + [1, 3, 7, 17, 41, 101, 239]
HISTORY = 15 + sum((k - 1) * d for k, d in zip(KERNELS, DILATIONS))


def require(ok, message):
    if not ok:
        raise ValueError(message)


def check_version(model):
    # Match the pinned CoreVersionSupportChecker in NAM/get_dsp.cpp and get_dsp.h.
    version = model.get("version")
    require(isinstance(version, str) and re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version),
            "Missing or malformed NAM version. Use a model with a numeric x.y.z version.")
    parts = tuple(map(int, version.split(".")))
    require((0, 5, 0) <= parts < (0, 8, 0) and parts[-1] <= 2147483647,
            f"Unsupported NAM version {version}.")
    if parts > (0, 7, 0):
        warnings.warn(f"NAM Core only partially supports version {version}.", stacklevel=2)


def read_lite(path):
    model = json.loads(path.read_text(encoding="utf-8"))
    check_version(model)
    meta = model.get("metadata") or {}
    if model["architecture"] == "SlimmableContainer":
        subs = []
        require(model["sample_rate"] == 48000 and "weights" in model,
                "Choose a 48 kHz NAM container including the weights field.")
        for entry in model["config"]["submodels"]:
            child = entry["model"]
            check_version(child)
            require(child["sample_rate"] == 48000, "All tiers must run at 48 kHz.")
            if len(child["weights"]) == 1871:
                subs.append(child)
        require(len(subs) == 1, "Choose a container with a single A2 Lite tier.")
        model = subs[0]
    cfg = model["config"]
    layer, = cfg["layers"]
    require(model["architecture"] == "WaveNet" and model["sample_rate"] == 48000
            and cfg.get("head") is None and cfg.get("condition_dsp") is None
            and cfg.get("in_channels", 1) == 1 and math.isfinite(cfg["head_scale"])
            and layer["channels"] == layer["bottleneck"] == 3
            and layer["input_size"] == layer["condition_size"] == 1
            and layer["kernel_sizes"] == KERNELS and layer["dilations"] == DILATIONS
            and layer["activation"] == [{"type": "LeakyReLU", "negative_slope": 0.01}] * 23
            and layer["head"]["out_channels"] == 1 and layer["head"]["kernel_size"] == 16
            and layer["head"]["bias"] and layer["head"].get("head_dilation", 1) == 1
            and layer["layer1x1"]["active"] and layer["layer1x1"].get("groups", 1) == 1
            and not (layer.get("head1x1") or {}).get("active")
            and layer.get("groups_input", 1) == layer.get("groups_input_mixin", 1) == 1
            and not any((v or {}).get("active") for k, v in layer.items() if k.endswith("_film"))
            and not layer.get("gated") and layer.get("slimmable") is None
            and layer.get("gating_mode") in (None, ["none"] * 23)
            and layer.get("secondary_activation") in (None, [None] * 23)
            and len(model["weights"]) == 1871 and all(abs(v) <= 3.4e38 for v in model["weights"]),
            "Use a standard 48 kHz A2 Lite WaveNet.")
    calibration = {key: meta[key] for key in ("input_level_dbu", "output_level_dbu")
                   if meta.get(key) is not None and math.isfinite(meta[key])}
    model["metadata"] = dict(model.get("metadata") or {}, **calibration)
    return model


class Amp(torch.nn.Module):
    """The conditioner changes drive, output and pre-activation biases, with no intercept."""

    def __init__(self, base, anchor, span):
        super().__init__()
        self.base = base
        self.base_at = tuple(anchor)
        self.anchor, self.span = torch.tensor(anchor).float(), torch.tensor(span).float()
        self.coeffs = torch.nn.Parameter(torch.zeros(2 ** len(anchor) - 1, 2 + 23 * 3))
        self.w = torch.tensor(base["weights"], dtype=torch.float32)
        self.offsets = []
        offset = 3  # input rechannel
        for k in KERNELS:
            self.offsets.append(offset + k * 9)
            offset += k * 9 + 18  # conv bias, mixin, 1x1 matrix and bias

    def condition(self, at):
        x = (torch.as_tensor(at) - self.anchor) / self.span
        if x.shape[-1] == 2:
            x = torch.cat((x, x.prod(dim=-1, keepdim=True)), dim=-1)
        p = x @ self.coeffs
        # Keep the base model exact at its recorded settings and bound corrections.
        return p[..., :2].clamp(-2, 2).exp(), p[..., 2:].tanh() * 0.01

    def forward(self, dry, at):
        # A valid convolution consumes its lookback. No padded edge contributes to loss.
        levels, biases = self.condition(at)
        signal = dry[None, None, :]
        h = signal * (self.w[:3, None] * levels[0])
        summed = 0
        for i, (k, d, b) in enumerate(zip(KERNELS, DILATIONS, self.offsets)):
            conv = self.w[b - 9 * k:b].view(3, 3, k)
            bias = self.w[b:b + 3] + biases[i * 3:i * 3 + 3]
            z = F.conv1d(h, conv, bias, dilation=d)
            cut = (k - 1) * d
            signal = signal[:, :, cut:]
            z = z + (self.w[b + 3:b + 6, None] * levels[0]) * signal
            act = F.leaky_relu(z, 0.01)
            summed = act if i == 0 else summed[:, :, cut:] + act
            if i < 22:
                h = h[:, :, cut:] + F.conv1d(act, self.w[b + 6:b + 15].view(3, 3, 1),
                                             self.w[b + 15:b + 18])
        y = F.conv1d(summed, self.w[-50:-2].view(1, 3, 16), self.w[-2:-1])
        return y[0, 0] * (self.w[-1] * levels[1])

    @torch.no_grad()
    def freeze(self, at):
        levels, biases = self.condition(at)
        w = self.w.clone()
        # The raw input feeds both the initial projection and all 23 mixin paths.
        w[:3] *= levels[0]
        for i, b in enumerate(self.offsets):
            w[b:b + 3] += biases[i * 3:i * 3 + 3]
            w[b + 3:b + 6] *= levels[0]
        w[-1] *= levels[1]
        require(torch.isfinite(w).all(), "Nonfinite weights. No bank was saved.")
        # Drop stale loudness, gain and validation results while retaining calibration.
        metadata = {k: v for k, v in self.base["metadata"].items()
                    if k in ("input_level_dbu", "output_level_dbu") and v is not None}
        metadata["dynamic_amp"] = {"estimated": tuple(at) != self.base_at, "at": list(at)}
        return dict(self.base, config=dict(self.base["config"], head_scale=float(w[-1])),
                    weights=w.tolist(), metadata=metadata)


def coordinates(at, n):
    require(len(at) == n and all(type(x) in (float, int) and 0 <= x <= 10
                                and round(x, 3) == x for x in at),
            "Use one 0–10 value per dial, with at most three decimals.")
    return tuple(float(x) if x else 0. for x in at)


def axes(points):
    bounds = [sorted(set(values)) for values in zip(*points)]
    require(all(len(axis) > 1 for axis in bounds) and
            sorted(points) == list(itertools.product(*bounds)),
            "Vary each knob independently. Provide one take per grid point.")
    return bounds


def blend_weights(bounds, point):
    """Match the rectangular linear hats in CaptureGrid.h."""
    terms = []
    for values, x in zip(bounds, point):
        lo, hi = max(v for v in values if v <= x), min(v for v in values if v >= x)
        if lo == hi:
            terms.append([(x, 1.)])
        else:
            t = (x - lo) / (hi - lo)
            terms.append([(lo, 1 - t), (hi, t)])
    for terms_at_corner in itertools.product(*terms):
        p, w = zip(*terms_at_corner)
        yield p, math.prod(w)


@torch.no_grad()
def render(model, dry):
    # Bound temporary layer buffers even on minute-long references.
    point = model.base_at
    return torch.cat([model(dry[i:i + HISTORY + 48000], point)
                      for i in range(0, len(dry) - HISTORY, 48000)])


def take(folder, item, amp, originals=None):
    def read(key):
        with sf.SoundFile(folder / item[key]) as audio:
            require(audio.samplerate == 48000 and audio.channels == 1
                    and HISTORY + 2048 <= len(audio) <= 48000 * 60,
                    "Use mono 48 kHz audio between 0.175 and 60 seconds.")
            return torch.from_numpy(audio.read(dtype="float32"))

    dry = read("dry")
    if Path(item["wet"]).suffix.lower() == ".nam":
        teacher = read_lite(folder / item["wet"])
        for key in ("input_level_dbu", "output_level_dbu"):
            require(teacher["metadata"].get(key) == amp.base["metadata"].get(key),
                    "Capture calibration differs. Supply level-matched wet WAV files.")
        model = Amp(teacher, [0], [1])
        if originals is not None:
            originals[tuple(item["at"])] = model
        wet = render(model, F.pad(dry, (HISTORY, 0)))
    else:
        wet = read("wet")
    require(len(dry) == len(wet) and all(t.isfinite().all() and t[HISTORY:].square().mean() > 1e-10
                                         for t in (dry, wet)),
            "Check alignment, lengths and levels of the dry and wet tracks.")
    return dry, wet


def train(amp, records, steps):
    rng = torch.Generator().manual_seed(7)
    optimizer = torch.optim.Adam(amp.parameters(), lr=0.035)
    size = HISTORY + 2048
    # No intercept means the reference point has an identically zero gradient.
    points = [p for p in records if p != amp.base_at]
    for step in range(steps):
        point = points[step % len(points)]
        dry, wet = records[point]
        start = torch.randint(len(dry) - size + 1, (), generator=rng).item()
        target = wet[start + HISTORY:start + size]
        if target.square().mean() < 1e-10:
            continue
        estimate = amp(dry[start:start + size], point)
        loss = (estimate - target).square().sum() / target.square().sum()
        require(torch.isfinite(loss), "Training diverged. Check levels and sample alignment.")
        optimizer.zero_grad()
        loss.backward()
        torch.nn.utils.clip_grad_norm_(amp.parameters(), 1.)
        optimizer.param_groups[0]["lr"] = 0.035 * (1 - 0.95 * step / steps)
        optimizer.step()


def errors(amp, bank, point, bounds, data, original_grid=None):
    dry, wet = data
    target = wet[HISTORY:]

    def esr(y):
        return ((y - target).square().sum() / target.square().sum()).item()

    # Exercise the serialized weights, including the actual neighbouring points in Blend.
    def blend(axes, models):
        return sum(w * render(models[p], dry) for p, w in blend_weights(axes, point))

    scores = {"at": point, "reference_esr": esr(render(amp, dry)), "blend_esr": esr(blend(bounds, bank))}
    if original_grid is not None:
        corners = [[axis[0], axis[-1]] for axis in bounds]
        if corners != bounds:
            scores["corners_only_esr"] = esr(blend(corners, bank))
        # Use the local cell of the original grid, which may have different
        # spacing from the export. A wet WAV cannot be replayed on this DI.
        train_axes, originals = original_grid
        if all(p in originals for p, _ in blend_weights(train_axes, point)):
            scores["original_blend_esr"] = esr(blend(train_axes, originals))
    return scores


def run(manifest, output, steps, limit):
    doc = json.loads(manifest.read_text(encoding="utf-8"))
    names = doc["controls"]
    n = len(names)
    require(1 <= n <= 2 and len(set(names)) == n and all(d in DIALS for d in names),
            "Choose one or two distinct Dynamic Amp controls.")
    anchor = coordinates(doc["base_at"], n)
    fit = [coordinates(row["at"], n) for row in doc["fit"]]
    require(2 <= len(fit) <= 12 and anchor in fit, "Provide 2–12 fit points including base_at.")
    train_axes = axes(fit)
    export = [coordinates(row, n) for row in doc["export"]]
    require(2 <= len(export) <= 6 and anchor in export, "Export two to six points including base_at.")
    grid = axes(export)
    for axis, source in zip(grid, train_axes):
        require((axis[0], axis[-1]) == (source[0], source[-1]),
                "Export the same range you measured.")
    checks = [coordinates(row["at"], n) for row in doc["check"]]
    require(1 <= len(checks) <= 12 and len(set(checks)) == len(checks) and all(
        p not in fit and all(axis[0] <= x <= axis[-1] for axis, x in zip(grid, p))
        for p in checks), "Reserve distinct, untrained positions inside the measured range.")
    require(all(any(axis[0] < p[i] < axis[-1] for p in checks) for i, axis in enumerate(grid)),
            "Check at least one interior position for each dial.")
    require(steps >= len(fit) and 0 < limit < 1, "Check the number of steps and ESR limit.")
    require(not output.exists(), "Use a new output directory.")
    folder = manifest.parent
    sources = [(folder / r["wet"]).resolve() for r in doc["fit"] + doc["check"]]
    require(len(set(sources)) == len(sources), "Each dial position needs its own wet reference.")
    amp = Amp(read_lite(folder / doc["base"]), anchor, [v[-1] - v[0] for v in train_axes])
    originals = {anchor: amp}
    data = {p: take(folder, row, amp, originals) for p, row in zip(fit, doc["fit"])}
    train(amp, data, steps)
    with tempfile.TemporaryDirectory(dir=output.parent) as stage:
        bank = {}
        for point in export:
            title = "Learned " + " ".join(f"{key} {x:g}" for key, x in zip(names, point))
            model = amp.freeze(point)
            model["metadata"]["name"] = title
            model["metadata"]["dynamic_amp"]["controls"] = names
            filename = Path(stage) / (title + ".nam")
            filename.write_text(json.dumps(model, allow_nan=False), encoding="utf-8")
            bank[point] = Amp(read_lite(filename), [0], [1])
        fit_scores = [errors(amp, bank, p, grid, data[p]) for p in fit]
        scores = [errors(amp, bank, p, grid, take(folder, row, amp), (train_axes, originals))
                  for p, row in zip(checks, doc["check"])]
        report = {"controls": names, "base_at": anchor, "steps": steps, "max_esr": limit,
                  "fit": fit_scores, "export": export, "checks": scores}
        print(json.dumps(report, indent=2, allow_nan=False))
        require(all(s["blend_esr"] <= limit and s["blend_esr"] < s["reference_esr"]
                    and s["blend_esr"] <= s.get("corners_only_esr", 1.) + 1e-8 for s in scores),
                "Holdout failed. Check alignment or measure a closer setting. No bank was saved.")
        require(all(s["blend_esr"] <= limit for s in fit_scores),
                "Poor fit at a measured setting. No bank was saved.")
        require(all(s["blend_esr"] < s["original_blend_esr"] for s in scores if "original_blend_esr" in s),
                "The original NAM Blend was at least as accurate on a holdout. Keep the original models.")
        (Path(stage) / "validation.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        Path(stage).rename(output)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--steps", type=int, default=300)
    parser.add_argument("--max-esr", type=float, default=0.1)
    args = parser.parse_args()
    torch.set_num_threads(2)
    try:
        run(args.manifest, args.output, args.steps, args.max_esr)
    except (ValueError, KeyError, TypeError, OSError, RuntimeError, AttributeError) as error:
        parser.error(str(error))
