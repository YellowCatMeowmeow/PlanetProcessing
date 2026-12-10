//! UTC in 100 ns ticks from year 0001, the epoch used by SER and the C++ engine.
use chrono::{Datelike, NaiveDate, Timelike};

pub const TICKS_PER_SECOND: u64 = 10_000_000;
pub const MAX_TICKS: u64 = 3_155_378_975_999_999_999;
pub const FILETIME_EPOCH: u64 = 504_911_232_000_000_000;

/// Interpret a SER timestamp as Windows FILETIME ticks since 1601.
pub fn to_filetime(ticks: u64) -> Option<u64> {
    (ticks <= MAX_TICKS).then_some(())?;
    ticks.checked_sub(FILETIME_EPOCH)
}

pub fn from_filetime(ticks: u64) -> Option<u64> {
    ticks
        .checked_add(FILETIME_EPOCH)
        .filter(|&t| t <= MAX_TICKS)
}

/// ISO date and time with optional fractional seconds and Z or ±HH:MM.
/// UTC without a suffix matches the FITS conventions of the C++ reader.
pub fn parse(text: &str) -> Option<u64> {
    let mut text = text.strip_suffix('Z').unwrap_or(text);
    let mut offset = 0;
    if text.len() >= 25 {
        let tail = text.get(text.len() - 6..)?;
        if tail.starts_with(['+', '-']) {
            let hours = number(tail.get(1..3)?)?;
            let minutes = number(tail.get(4..6)?)?;
            if tail.as_bytes()[3] != b':'
                || hours > 14
                || minutes > 59
                || (hours == 14 && minutes != 0)
            {
                return None;
            }
            offset = i64::from(hours * 3600 + minutes * 60);
            if tail.starts_with('-') {
                offset = -offset;
            }
            text = text.get(..text.len() - 6)?;
        }
    }
    let separators = text.as_bytes().get(..19)?;
    if separators[4] != b'-'
        || separators[7] != b'-'
        || !matches!(separators[10], b'T' | b' ')
        || separators[13] != b':'
        || separators[16] != b':'
    {
        return None;
    }
    let year = number(text.get(..4)?)?;
    if year == 0 {
        return None;
    }
    let date = NaiveDate::from_ymd_opt(
        year as i32,
        number(text.get(5..7)?)?,
        number(text.get(8..10)?)?,
    )?;
    let time = date.and_hms_opt(
        number(text.get(11..13)?)?,
        number(text.get(14..16)?)?,
        number(text.get(17..19)?)?,
    )?;
    let mut fraction = 0;
    if text.len() > 19 {
        let digits = text.get(19..)?.strip_prefix('.')?.as_bytes();
        if digits.is_empty() || !digits.iter().all(u8::is_ascii_digit) {
            return None;
        }
        for index in 0..7 {
            fraction = fraction * 10 + u64::from(digits.get(index).map_or(0, |d| d - b'0'));
        }
        if digits.get(7).is_some_and(|&d| d >= b'5') {
            fraction += 1;
        }
    }
    let seconds = u64::try_from(
        i64::from(date.num_days_from_ce() - 1) * 86_400
            + i64::from(time.num_seconds_from_midnight())
            - offset,
    )
    .ok()?;
    let ticks = seconds * TICKS_PER_SECOND + fraction;
    (1..=MAX_TICKS).contains(&ticks).then_some(ticks)
}

pub fn format(ticks: u64) -> Option<String> {
    if !(1..=MAX_TICKS).contains(&ticks) {
        return None;
    }
    let seconds = ticks / TICKS_PER_SECOND;
    let date = NaiveDate::from_num_days_from_ce_opt((seconds / 86_400 + 1) as i32)?;
    Some(format!(
        "{date}T{:02}:{:02}:{:02}.{:07}",
        seconds / 3600 % 24,
        seconds / 60 % 60,
        seconds % 60,
        ticks % TICKS_PER_SECOND
    ))
}

fn number(text: &str) -> Option<u32> {
    if text.is_empty() || !text.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    text.parse().ok()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn utc_precision_and_filetime_epoch() {
        let ticks = parse("2024-03-01T08:00:00.12345675+08:00").unwrap();
        assert_eq!(
            format(ticks).as_deref(),
            Some("2024-03-01T00:00:00.1234568")
        );
        assert_eq!(parse("1601-01-01T00:00:00Z"), Some(FILETIME_EPOCH));
        assert_eq!(from_filetime(to_filetime(ticks).unwrap()), Some(ticks));
        assert_eq!(parse("2023-02-29T00:00:00"), None);
        assert_eq!(parse("2024-02-29"), None);
    }
}
