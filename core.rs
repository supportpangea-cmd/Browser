// core.rs - ядро NOX Browser: реестр доменов .nox (Rust, C ABI для C++).
// Сборка: rustc --edition 2021 --crate-type staticlib -C opt-level=3 core.rs -o libcore.a

use std::collections::HashMap;
use std::ffi::{CStr, CString};
use std::os::raw::c_char;
use std::ptr;
use std::sync::{Mutex, OnceLock};

const MAX_HTML: usize = 512 * 1024;

const START_PAGE: &str = r##"<!DOCTYPE html><html lang="ru"><head><meta charset="utf-8"><title>Начало</title>
<style>body{font:16px/1.6 system-ui,sans-serif;color:#1d2330;margin:0;padding:40px 24px}main{max-width:560px;margin:0 auto}h1{font-size:26px;margin-bottom:12px}p{margin-bottom:10px;color:#4a5368}</style></head>
<body><main><h1>Локальный реестр работает</h1>
<p>Эта страница хранится в ядре на Rust и отдана через сервер на C++.</p>
<p>Чтобы добавить свой сайт, нажми «Создать сайт» справа от адресной строки.</p>
<p>Проверка ссылок между сайтами: <a href="start.nox">start.nox</a></p></main></body></html>"##;

fn registry() -> &'static Mutex<HashMap<String, String>> {
    static REG: OnceLock<Mutex<HashMap<String, String>>> = OnceLock::new();
    REG.get_or_init(|| {
        let mut m = HashMap::new();
        m.insert("start.nox".to_string(), START_PAGE.to_string());
        Mutex::new(m)
    })
}

// Имя вида "label.nox": label из a-z, 0-9 и дефиса, 1..63 символа, без дефиса по краям.
fn valid(name: &str) -> bool {
    let Some(label) = name.strip_suffix(".nox") else {
        return false;
    };
    !label.is_empty()
        && label.len() <= 63
        && !label.starts_with('-')
        && !label.ends_with('-')
        && label
            .bytes()
            .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-')
}

unsafe fn to_str<'a>(p: *const c_char) -> Option<&'a str> {
    if p.is_null() {
        return None;
    }
    CStr::from_ptr(p).to_str().ok()
}

/// 1 - имя корректно, 0 - нет.
#[no_mangle]
pub unsafe extern "C" fn nox_valid_name(name: *const c_char) -> i32 {
    match to_str(name) {
        Some(n) if valid(n) => 1,
        _ => 0,
    }
}

/// Создаёт или обновляет сайт. 1 - успех, 0 - ошибка (имя, пустой HTML, размер).
#[no_mangle]
pub unsafe extern "C" fn nox_register(name: *const c_char, html: *const c_char) -> i32 {
    let (Some(name), Some(html)) = (to_str(name), to_str(html)) else {
        return 0;
    };
    if !valid(name) || html.is_empty() || html.len() > MAX_HTML {
        return 0;
    }
    let Ok(mut reg) = registry().lock() else {
        return 0;
    };
    reg.insert(name.to_string(), html.to_string());
    1
}

/// Возвращает HTML сайта (строку нужно освободить через nox_free) или NULL.
#[no_mangle]
pub unsafe extern "C" fn nox_resolve(name: *const c_char) -> *mut c_char {
    let Some(name) = to_str(name) else {
        return ptr::null_mut();
    };
    if !valid(name) {
        return ptr::null_mut();
    }
    let Ok(reg) = registry().lock() else {
        return ptr::null_mut();
    };
    match reg.get(name) {
        Some(html) => CString::new(html.as_str())
            .map(CString::into_raw)
            .unwrap_or(ptr::null_mut()),
        None => ptr::null_mut(),
    }
}

/// Освобождает строку, полученную из nox_resolve.
#[no_mangle]
pub unsafe extern "C" fn nox_free(p: *mut c_char) {
    if !p.is_null() {
        drop(CString::from_raw(p));
    }
}
