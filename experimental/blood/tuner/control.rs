// Same 32-lag search and reduction order as the Blood comparison.
fn period(window: &[f32], yin: &mut [f32], lo: usize, hi: usize, threshold: f64) -> usize {
    let mut samples = [0.0_f64; 2080];
    for (dst, &src) in samples.iter_mut().zip(window) {
        *dst = f64::from(src);
    }
    yin[0] = 1.0;
    let mut total = 0.0;
    let mut best = 0;
    for first in (1..=hi).step_by(32) {
        let mut diff = [0.0_f64; 32];
        for i in 0..window.len() - hi {
            let frame = &samples[i + first..i + first + 32];
            for (sum, &delayed) in diff.iter_mut().zip(frame) {
                let d = samples[i] - delayed;
                *sum += d * d;
            }
        }
        for lag in first..=(first + 31).min(hi) {
            let v = diff[lag - first];
            total += v;
            let y = if total > 0.0 {
                (v * lag as f64 / total) as f32
            } else {
                1.0
            };
            yin[lag] = y;
            if lag < lo {
                continue;
            }
            if lag > lo && f64::from(yin[lag - 1]) < threshold && y >= yin[lag - 1] {
                return lag - 1;
            }
            if y < yin[best] {
                best = lag;
            }
        }
    }
    if f64::from(yin[hi]) < threshold {
        hi
    } else if yin[best] <= 0.3 {
        best
    } else {
        1
    }
}

/// # Safety
/// Caller provides aligned, disjoint, live arrays of the stated lengths.
/// The output is writable and is not accessed concurrently.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rust_yin(
    src: *const f32,
    n: usize,
    dst: *mut f32,
    count: usize,
    lo: usize,
    hi: usize,
    threshold: f64,
) -> usize {
    if n != 2048
        || hi >= 1024
        || count <= hi
        || lo < 2
        || lo > hi
        || src.is_null()
        || dst.is_null()
        || !src.is_aligned()
        || !dst.is_aligned()
    {
        return 0;
    }
    let input = unsafe { std::slice::from_raw_parts(src, n) };
    let output = unsafe { std::slice::from_raw_parts_mut(dst, hi + 1) };
    period(input, output, lo, hi, threshold)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn rejects_bad_lag_ranges_without_touching_scratch() {
        let x = [0.0; 2048];
        let mut y = [2.0; 1024];
        for (lo, hi, count) in [(1, 3, 4), (4, 3, 4), (2, 1024, 1024), (2, 63, 63)] {
            let lag = unsafe { rust_yin(x.as_ptr(), x.len(), y.as_mut_ptr(), count, lo, hi, 0.1) };
            assert_eq!(lag, 0);
            assert!(y.iter().all(|&v| v == 2.0));
        }
    }

    #[test]
    fn covers_a_partial_group_and_a_minimum_at_the_last_lag() {
        let x: [f32; 2048] = std::array::from_fn(|i| (i % 65) as f32);
        let mut y = [0.0; 1024];
        assert_eq!(period(&x, &mut y, 2, 65, 0.1), 65);
        assert_eq!(period(&[0.0; 2048], &mut y, 2, 1023, 0.1), 1);
    }
}
