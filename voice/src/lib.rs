//! C API of bloodvoice.h over tinyasr. No panic crosses the boundary: every entry point goes through `guard`.

use std::ffi::{CStr, c_char};
use std::panic::{AssertUnwindSafe, catch_unwind};

use tinyasr::{DEFAULT_BEAM, Models, Transcription, VadState};

const CHUNK: usize = 512;
const PAD: usize = 4800; // 0.3 s
const MAX_SAMPLES: usize = 16_000 * 600;

pub struct BvEngine {
    models: Models,
    state: VadState, // of the live stream
    phrases: Vec<String>,
}

fn guard<R>(on_panic: R, f: impl FnOnce() -> R) -> R {
    catch_unwind(AssertUnwindSafe(f)).unwrap_or_else(|payload| {
        // dropping a payload may itself panic
        std::mem::forget(payload);
        on_panic
    })
}

/// Copies `s`, cut at a character boundary, and a NUL. Returns the bytes copied.
/// SAFETY: `out` is null or has `cap` writable bytes.
unsafe fn put(s: &str, out: *mut c_char, cap: usize) -> usize {
    if out.is_null() || cap == 0 {
        return 0;
    }
    let mut n = s.len().min(cap - 1);
    while !s.is_char_boundary(n) {
        n -= 1;
    }
    unsafe {
        std::ptr::copy_nonoverlapping(s.as_ptr(), out.cast::<u8>(), n);
        *out.add(n) = 0;
    }
    n
}

/// SAFETY: `s` is null or NUL-terminated.
unsafe fn text<'a>(s: *const c_char, what: &str) -> Result<&'a str, String> {
    if s.is_null() {
        return Err(format!("{what} is NULL"));
    }
    unsafe { CStr::from_ptr(s) }.to_str().map_err(|_| format!("{what} is not UTF-8"))
}

fn open(asr: &str, vad: &str, phrase: &str) -> Result<BvEngine, String> {
    std::fs::File::open(vad).map_err(|e| format!("{vad}: {e}"))?;
    std::fs::File::open(asr).map_err(|e| format!("{asr}: {e}"))?;
    let models = Models::load_file(asr, vad).map_err(String::from)?;
    // fails here, not at the first segment, if the model has no English
    Transcription::new(&models, "en", DEFAULT_BEAM)?;
    let phrase = phrase.trim();
    let mut phrases = Vec::new();
    if let Some(first) = phrase.chars().next() {
        phrases.push(phrase.to_string());
        // tinyasr adds "clip that shit" and "Clip That Shit" by itself, not the sentence start "Clip that shit"
        let sentence: String = first.to_uppercase().chain(phrase.chars().skip(1)).collect();
        if sentence != phrase {
            phrases.push(sentence);
        }
    }
    Ok(BvEngine { models, state: VadState::new(), phrases })
}

fn transcribe(e: &BvEngine, pcm: &[f32]) -> Result<String, String> {
    let mut t = Transcription::new(&e.models, "en", DEFAULT_BEAM)?;
    let phrases: Vec<&str> = e.phrases.iter().map(String::as_str).collect();
    t.set_context_phrases(&phrases, 0.0); // 0: the default score
    let silence = [0.0; PAD];
    t.push(&silence);
    t.push(pcm);
    t.push(&silence);
    t.finish();
    let mut s = String::new();
    for w in t.flatten() {
        if !s.is_empty() && !w.join {
            s.push(' ');
        }
        s.push_str(&w.text);
    }
    Ok(s)
}

/// # Safety
/// Strings are null or NUL-terminated; `err` is null or has `err_len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn bv_open(asr_path: *const c_char, vad_path: *const c_char, phrase: *const c_char, err: *mut c_char, err_len: usize) -> *mut BvEngine {
    unsafe { put("", err, err_len) };
    let r = guard(Err("internal error while loading (panic)".to_string()), || {
        let (asr, vad) = unsafe { (text(asr_path, "asr_path")?, text(vad_path, "vad_path")?) };
        let phrase = if phrase.is_null() { "" } else { unsafe { text(phrase, "phrase")? } };
        open(asr, vad, phrase).map(|e| Box::into_raw(Box::new(e)))
    });
    r.unwrap_or_else(|e| {
        unsafe { put(&e, err, err_len) };
        std::ptr::null_mut()
    })
}

/// # Safety
/// `e` is null or came from `bv_open` and is not used again.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn bv_close(e: *mut BvEngine) {
    if !e.is_null() {
        guard((), || drop(unsafe { Box::from_raw(e) }));
    }
}

/// # Safety
/// `e` is null or a live engine; `pcm` is null or has 512 floats.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn bv_vad(e: *mut BvEngine, pcm: *const f32) -> f32 {
    let Some(e) = (unsafe { e.as_mut() }) else { return 0.0 };
    if pcm.is_null() {
        return 0.0;
    }
    let p = guard(f32::NAN, || e.models.vad().chunk(&mut e.state, unsafe { std::slice::from_raw_parts(pcm, CHUNK) }));
    if p.is_finite() {
        return p;
    }
    // a panic, or a NaN / infinite sample that would stay in the state for good
    guard((), || e.state = VadState::new());
    0.0
}

/// # Safety
/// `e` is null or a live engine.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn bv_vad_reset(e: *mut BvEngine) {
    if let Some(e) = unsafe { e.as_mut() } {
        guard((), || e.state = VadState::new());
    }
}

/// # Safety
/// `e` is null or a live engine; `pcm` is null or has `samples` floats; `out` is null or has `out_len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn bv_transcribe(e: *mut BvEngine, pcm: *const f32, samples: usize, out: *mut c_char, out_len: usize) -> i32 {
    unsafe { put("", out, out_len) };
    let Some(e) = (unsafe { e.as_ref() }) else { return -1 };
    if out.is_null() || out_len == 0 || samples > MAX_SAMPLES || (pcm.is_null() && samples > 0) {
        return -1;
    }
    if samples == 0 {
        return 0;
    }
    guard(-1, || {
        let pcm = unsafe { std::slice::from_raw_parts(pcm, samples) };
        if pcm.iter().any(|x| !x.is_finite()) {
            return -1;
        }
        match transcribe(e, pcm) {
            Ok(s) => unsafe { put(&s, out, out_len) as i32 },
            Err(_) => -1,
        }
    })
}

/// # Safety
/// Strings are null or NUL-terminated; `err` is null or has `err_len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn bv_bake(from: *const c_char, to: *const c_char, err: *mut c_char, err_len: usize) -> i32 {
    unsafe { put("", err, err_len) };
    let r = guard(Err("internal error (panic)".to_string()), || {
        let (from, to) = unsafe { (text(from, "from")?, text(to, "to")?) };
        tinyasr::store::bake(from.as_ref(), to.as_ref())
    });
    match r {
        Ok(()) => 1,
        Err(e) => {
            unsafe { put(&e, err, err_len) };
            0
        }
    }
}
