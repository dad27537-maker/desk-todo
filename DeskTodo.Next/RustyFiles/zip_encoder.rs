// Each worker handles one file at a time. Keep its Deflate tables but
// detach the output and reset all history at every ZIP entry boundary.
fn encode_entry(raw: &[u8], level: u32) -> io::Result<Vec<u8>> {
    type Encoder = DeflateEncoder<Vec<u8>>;
    thread_local! {
        static CACHE: std::cell::Cell<Option<(u32, Encoder)>> = const { std::cell::Cell::new(None) };
    }
    CACHE.with(|cache| {
        let mut encoder = match cache.take() {
            Some((previous, encoder)) if previous == level => encoder,
            _ => DeflateEncoder::new(Vec::new(), Compression::new(level.min(9))),
        };
        encoder.get_mut().reserve((raw.len() / 2 + 64).min(1024));
        encoder.write_all(raw)?;
        let output = encoder.reset(Vec::new())?;
        cache.set(Some((level, encoder)));
        Ok(output)
    })
}
