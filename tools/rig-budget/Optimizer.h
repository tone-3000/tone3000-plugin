struct Limits {
  double percent, db;
};

Limits parseLimits(const String& percent, const String& db) {
  auto number = [](const String& text, double maximum, const char* message) {
    std::istringstream input(text.toStdString());
    input.imbue(std::locale::classic());
    double value = 0;
    check(text.containsOnly("0123456789.") && (input >> value) && input.eof() &&
              std::isfinite(value) && value >= 0 && value <= maximum, message);
    return value;
  };
  return {number(percent, 200, "Use a residual limit from 0 to 200 percent."),
          number(db, 120, "Use a level limit from 0 to 120 dB.")};
}

// XOR each mask with the saved settings. The reference stays first, even
// for mixed rigs. No assumption about additive cost or independent sound.
std::vector<Trial> allChoices(const Plan& saved) {
  check(saved.size() <= 4, "Rig Optimizer supports up to four active adjustable blocks.");
  std::vector<Trial> trials;
  for (unsigned mask = 0; mask < (1u << saved.size()); ++mask) {
    auto plan = saved;
    for (size_t i = 0; i < saved.size(); ++i)
      if (mask & (1u << i))
        plan[i] = !saved[i];
    trials.emplace_back(std::move(plan));
  }
  return trials;
}

struct Measurement {
  double cost, tail, residualPercent = 0, levelDb = 0;
};

Measurement measure(const Trial& trial) {
  check(trial.runs.size() == rounds && trial.errors.size() == rounds, "Incomplete measurements.");
  Measurement m{trial.median(&Timing::p50), trial.median(&Timing::p99)};
  for (const auto& error : trial.errors) {
    check(std::isfinite(error.relative) && std::isfinite(error.levelDb), "Invalid waveform difference.");
    m.residualPercent = std::max(m.residualPercent, 100 * error.relative);
    m.levelDb = std::max(m.levelDb, std::abs(error.levelDb));
  }
  return m;
}

bool withinLimits(const Measurement& m, Limits limits) {
  return m.residualPercent <= limits.percent && m.levelDb <= limits.db;
}

Pick optimize(const std::vector<Trial>& trials, double deadline, Limits limits, Json& info) {
  const auto& original = trials.front();
  const auto reference = measure(original);
  const bool stable = withinLimits(reference, limits);
  const auto fastestOriginal = original.sorted(&Timing::p50).front();
  info["optimizer"] = {{"max_residual_percent", limits.percent}, {"max_level_change_db", limits.db},
                       {"objective", "median_p50_us"}, {"minimum_saving_percent", 5}};
  size_t best = 0;
  auto winner = reference;
  for (size_t i = 0; i < trials.size(); ++i) {
    const auto& trial = trials[i];
    if (!trial.rejection.empty())
      continue;
    const auto m = measure(trial);
    auto& row = info["trials"][i];
    row["median_p50_us"] = m.cost;
    row["median_p99_us"] = m.tail;
    row["worst_residual_percent"] = m.residualPercent;
    row["max_abs_level_change_db"] = m.levelDb;
    for (size_t pass = 0; pass < trial.errors.size(); ++pass) {
      auto& run = row["passes"][pass];
      run["residual_rms_ratio"] = trial.errors[pass].relative;
      run["level_change_db"] = trial.errors[pass].levelDb;
    }

    if (i == 0)
      row["status"] = stable ? "original" : "unstable original";
    else if (!stable)
      row["status"] = "unstable original";
    else if (!withinLimits(m, limits))
      row["status"] = "outside sound limits";
    else if (trial.overruns() != 0)
      row["status"] = "missed deadline";
    else if (trial.sorted(&Timing::p99).back() > 0.8 * deadline)
      row["status"] = "insufficient headroom";
    else if (trial.sorted(&Timing::p50).back() >= fastestOriginal || m.cost > 0.95 * reference.cost)
      row["status"] = "uncertain savings";
    else if (m.tail >= reference.tail)
      row["status"] = "no p99 improvement";
    else {
      row["status"] = "eligible";
      // Exact ties retain the first mask, independent of the listening labels.
      auto rank = [](const Measurement& x) {
        return std::tie(x.cost, x.tail, x.residualPercent, x.levelDb);
      };
      if (rank(m) < rank(winner)) {
        best = i;
        winner = m;
      }
    }
  }
  if (!stable)
    return {0, "Keep the original. Even its repeat renders exceeded the sound limits."};
  if (!best)
    return {0, "Keep the original. No faster setting passed every sound and timing check."};
  const double saving = 100.0 * (1.0 - winner.cost / reference.cost);
  info["optimizer"]["saving_percent"] = saving;
  return {best, String(saving, 1) + "% less median callback time. Check the sound before saving."};
}
