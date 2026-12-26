// "need" includes both the input and output buffers. Keep a short queue
// for tiny members without forcing medium-sized files onto one thread.
fn zip_window(need: u64, maximum: u64) -> u64 {
    need.saturating_mul(3).clamp(4 << 20, maximum)
}

// Only bypass Deflate at ordinary levels when three distributed samples
// have flat histograms and almost no matching strings. Use the complete
// Deflate history size so repeated binary blocks are still compressed.
fn unlikely_to_deflate(raw: &[u8], level: u32) -> bool {
    const WINDOW: usize = 32768;
    if !(1..=4).contains(&level) || raw.len() < 2 * WINDOW {
        return false;
    }
    // A short repeating prefix costs almost nothing to test. Favor Deflate
    // if it matches, even if the rest of the file is binary.
    if raw[..64].is_ascii() || raw[64..256].windows(16).any(|x| x == &raw[..16]) {
        return false;
    }
    for i in 0..3 {
        let start = i * (raw.len() - WINDOW) / 2;
        let block = &raw[start..start + WINDOW];
        let mut frequency = [0u16; 256];
        for &byte in block {
            frequency[byte as usize] += 1;
        }
        let spread: i64 = frequency.iter().map(|&n| (i64::from(n) - 128).pow(2)).sum();
        if spread > 44000 {
            return false;
        }
        // Sample by content, not by offset: a copy can start on any byte.
        // Filter eight candidate starts at once before loading the suffix.
        let anchor = frequency
            .iter()
            .enumerate()
            .max_by_key(|&(_, n)| n)
            .unwrap()
            .0 as u8;
        const ONES: u64 = 0x0101_0101_0101_0101;
        let mask = u64::from(anchor) * ONES;
        let mut words = [0u32; 1024];
        let mut repeats = 0;
        for (i, group) in block[..WINDOW - 3].chunks_exact(8).enumerate() {
            let x = u64::from_le_bytes(group.try_into().unwrap()) ^ mask;
            let mut hits = x.wrapping_sub(ONES) & !x & (ONES << 7);
            while hits != 0 {
                let offset = i * 8 + hits.trailing_zeros() as usize / 8;
                hits &= hits - 1;
                let key = u32::from_le_bytes(block[offset..offset + 4].try_into().unwrap());
                let slot = (key.wrapping_mul(2654435761) >> 22) as usize;
                if words[slot] == key {
                    repeats += 1;
                    if repeats >= 2 {
                        return false;
                    }
                }
                words[slot] = key;
            }
        }
    }
    true
}

#[cfg(test)]
mod policy_tests {
    use super::unlikely_to_deflate;

    #[test]
    fn queue_budget_scales_with_the_next_member() {
        use super::zip_window;
        assert_eq!(zip_window(256 << 10, 16 << 20), 4 << 20);
        assert_eq!(zip_window(4 << 20, 16 << 20), 12 << 20);
        assert_eq!(zip_window(8 << 20, 16 << 20), 16 << 20);
    }

    #[test]
    fn keep_structured_and_repeated_data() {
        let mut seed = 47u32;
        let bytes: Vec<u8> = (0..131072)
            .map(|_| {
                seed ^= seed << 13;
                seed ^= seed >> 17;
                seed ^= seed << 5;
                seed as u8
            })
            .collect();
        assert!(unlikely_to_deflate(&bytes, 4));
        assert!(!unlikely_to_deflate(&bytes, 6));
        assert!(!unlikely_to_deflate(&bytes[..1024], 4));
        for period in [4095, 8192, 16384, 25000, 30001, 32000] {
            assert!(!unlikely_to_deflate(&bytes[..period].repeat(32), 4));
        }
        assert!(!unlikely_to_deflate(&vec![7; 100000], 4));
    }
}
