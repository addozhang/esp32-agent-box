use std::time::Duration;

use serde_json::Value;
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpStream;
use tokio::time::timeout;

fn clean_title(raw: &str) -> String {
    let first_line = raw.lines().next().unwrap_or("").trim();
    let collapsed: String = first_line
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ");
    let mut out = String::new();
    for (i, ch) in collapsed.chars().enumerate() {
        if i >= 64 {
            out.push_str("...");
            break;
        }
        out.push(ch);
    }
    out
}

/// Queries the local Antigravity Language Server for a conversation's title
/// (`annotations.title`, falling back to `state.summary`).
/// Requires LS address and CSRF token from the hook environment; never reads any local DB.
pub async fn fetch_conversation_title(
    ls_addr: &str,
    csrf: &str,
    conversation_id: &str,
) -> Option<String> {
    if ls_addr.is_empty() || csrf.is_empty() || conversation_id.is_empty() {
        return None;
    }

    let body = serde_json::json!({ "conversationId": conversation_id }).to_string();
    let req = format!(
        "POST /product.v1.ConversationService/GetConversation HTTP/1.1\r\n\
         Host: {ls_addr}\r\n\
         Content-Type: application/json\r\n\
         Connect-Protocol-Version: 1\r\n\
         x-antigravity-csrf-token: {csrf}\r\n\
         Content-Length: {len}\r\n\
         Connection: close\r\n\
         \r\n\
         {body}",
        ls_addr = ls_addr,
        csrf = csrf,
        len = body.len(),
        body = body,
    );

    let fut = async {
        let mut stream = TcpStream::connect(ls_addr).await.ok()?;
        stream.write_all(req.as_bytes()).await.ok()?;
        stream.flush().await.ok()?;
        let mut resp = Vec::with_capacity(2048);
        stream.read_to_end(&mut resp).await.ok()?;
        Some(resp)
    };

    let raw_resp = timeout(Duration::from_millis(500), fut).await.ok()??;
    let resp_str = String::from_utf8_lossy(&raw_resp);
    let (headers, body_part) = resp_str.split_once("\r\n\r\n")?;
    let status_line = headers.lines().next().unwrap_or("");
    if !status_line.contains("200") {
        return None;
    }

    // Handle chunked or plain JSON body cleanly by locating the outermost JSON object.
    let start = body_part.find('{')?;
    let end = body_part.rfind('}')?;
    let json_slice = &body_part[start..=end];
    let val: Value = serde_json::from_str(json_slice).ok()?;

    let title = val
        .get("annotations")
        .and_then(|a| a.get("title"))
        .and_then(|v| v.as_str())
        .map(clean_title)
        .filter(|s| !s.is_empty());

    if title.is_some() {
        return title;
    }

    val.get("state")
        .and_then(|s| s.get("summary"))
        .and_then(|v| v.as_str())
        .map(clean_title)
        .filter(|s| !s.is_empty())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_clean_title() {
        assert_eq!(clean_title("  Hello   World \n second line "), "Hello World");
        let long = "a".repeat(80);
        let cleaned = clean_title(&long);
        assert!(cleaned.ends_with("..."));
        assert_eq!(cleaned.chars().count(), 67);
    }
}
