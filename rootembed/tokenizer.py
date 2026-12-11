from __future__ import annotations

import json
import re
import string
from collections import defaultdict
from typing import Any, Iterable


_WORD_RE = re.compile(
    r"[A-Za-z0-9_]+(?:['’\-][A-Za-z0-9_]+)*"
    r"|[\u00c0-\u02af\u0370-\u052f\u0590-\u1fff\u3040-\u30ff\u3400-\u9fff\uac00-\ud7af]+"
)
_SPLIT_RE = re.compile(r"[\s\.,;:!?，。；：！？、|/\\()\[\]{}<>\"'“”‘’]+")


class Tokenizer:
    """Stable token occurrence scanner.

    ``auto`` keeps whitespace-delimited words intact, while no-whitespace CJK
    text is segmented with the final vocabulary when possible.  The history
    snapshot in the continuation state makes later vocabulary growth
    re-tokenizable, so this segmentation does not make two-stage expansion
    depend on when a word was introduced.
    """

    def __init__(
        self,
        vocab: Iterable[str] = (),
        *,
        mode: str = "auto",
        pattern: str | None = None,
        lowercase: bool = False,
    ):
        self.vocab = [str(word) for word in vocab]
        self.vocab_set = set(self.vocab)
        self.mode = (mode or "auto").lower()
        self.pattern = re.compile(pattern) if pattern else None
        self.lowercase = bool(lowercase)
        self._trie_children: dict[str, dict] = {}
        self._trie_terminal: dict[int, str] = {}
        self._build_trie()
        self._first_char: dict[str, list[str]] = defaultdict(list)
        for word in self.vocab:
            if word:
                self._first_char[word[0]].append(word)
        for words in self._first_char.values():
            words.sort(key=lambda item: (-len(item), item))

    def _build_trie(self) -> None:
        children: dict[str, dict] = {}
        for word in self.vocab:
            if not word:
                continue
            node = children
            for char in word:
                node = node.setdefault(char, {})
            node.setdefault("", word)
        self._trie_children = children

    def parse_tokens_value(self, value: Any) -> list[str] | None:
        if value is None:
            return None
        if isinstance(value, str):
            raw = value.strip()
            if not raw:
                return []
            if raw.startswith("["):
                try:
                    parsed = json.loads(raw)
                except json.JSONDecodeError:
                    parsed = None
                if isinstance(parsed, list):
                    return [str(item) for item in parsed if str(item)]
            return [item for item in _SPLIT_RE.split(raw) if item]
        if isinstance(value, (list, tuple)):
            return [str(item) for item in value if str(item)]
        return None

    def tokenize(self, text: str, tokens_override: Any = None) -> list[str]:
        override = self.parse_tokens_value(tokens_override)
        if override is not None:
            return self._normalize(override)
        text = "" if text is None else str(text)
        if not text.strip():
            return []
        if self.lowercase:
            text = text.lower()
        mode = self.mode
        if mode == "whitespace":
            return self._normalize(text.split())
        if mode == "char":
            return self._normalize([char for char in text if not char.isspace()])
        if mode == "regex":
            if self.pattern is not None:
                return self._normalize(self.pattern.findall(text))
            return self._normalize(_WORD_RE.findall(text))
        if mode in {"vocab", "vocab_scan", "substring"}:
            return self._vocab_scan(text)
        if mode in {"unicode", "words"}:
            return self._normalize(_WORD_RE.findall(text))
        chunks = [chunk for chunk in _SPLIT_RE.split(text) if chunk]
        if len(chunks) != 1 or self.pattern is not None:
            if self.pattern is not None:
                return self._normalize(self.pattern.findall(text))
            result: list[str] = []
            for chunk in chunks:
                result.extend(self._tokenize_chunk(chunk))
            return self._normalize(result)
        return self._normalize(self._tokenize_chunk(chunks[0]))

    def _normalize(self, tokens: Iterable[str]) -> list[str]:
        result = []
        for token in tokens:
            if token is None:
                continue
            token = str(token)
            if self.lowercase:
                token = token.lower()
            token = token.strip(string.punctuation + string.whitespace)
            if token:
                result.append(token)
        return result

    def _tokenize_chunk(self, chunk: str) -> list[str]:
        if chunk in self.vocab_set:
            return [chunk]
        if len(chunk) <= 1:
            return [chunk]
        scan = self._vocab_scan(chunk)
        if scan:
            covered = sum(len(word) for word in scan)
            if covered >= max(1, int(0.5 * len(chunk))):
                return scan
        return [chunk]

    def _vocab_scan(self, text: str) -> list[str]:
        result: list[str] = []
        index = 0
        length = len(text)
        while index < length:
            node = self._trie_children
            best = ""
            cursor = index
            while cursor < length and text[cursor] in node:
                node = node[text[cursor]]
                cursor += 1
                terminal = node.get("")
                if terminal:
                    best = terminal
            if best:
                result.append(best)
                index += len(best)
            else:
                index += 1
        return result

    def occurrences(self, text: str, tokens_override: Any = None) -> list[str]:
        return self.tokenize(text, tokens_override)

    def contains(self, text: str, word: str, tokens_override: Any = None) -> bool:
        return word in self.tokenize(text, tokens_override)
