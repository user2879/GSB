import { useCallback, useEffect, useMemo, useState } from 'react';
import {
  getPage,
  loadTranscription,
  navigation,
  type Transcription
} from './data/transcriptions';
import { ImagePane } from './components/ImagePane';
import { TranscriptionPane, type ParagraphView } from './components/TranscriptionPane';

function initialParams() {
  const params = new URLSearchParams(window.location.search);
  const pageIds = navigation.pages.map((p) => p.id);
  const langIds = navigation.languages.map((l) => l.id);
  const page = params.get('page');
  const lang = params.get('lang');
  return {
    pageId: page && pageIds.includes(page) ? page : navigation.pages[0].id,
    language: lang && langIds.includes(lang) ? lang : navigation.defaultLanguage
  };
}

export default function App() {
  const [{ pageId, language }, setState] = useState(initialParams);
  const [view, setView] = useState<ParagraphView>('paragraphs');
  const [transcription, setTranscription] = useState<Transcription | null>(null);
  const [fontsReady, setFontsReady] = useState(false);

  useEffect(() => {
    let settled = false;
    const finish = () => {
      if (!settled) {
        settled = true;
        setFontsReady(true);
      }
    };
    Promise.all([
      document.fonts.load('21px Naskh', 'بسم'),
      document.fonts.load('21px HebrewGlyphs', 'שלום')
    ])
      .then(finish)
      .catch(finish);
    const timeout = window.setTimeout(finish, 1500);
    return () => window.clearTimeout(timeout);
  }, []);

  useEffect(() => {
    let cancelled = false;
    loadTranscription(pageId, language).then((t) => {
      if (!cancelled) setTranscription(t);
    });
    return () => {
      cancelled = true;
    };
  }, [pageId, language]);

  const page = getPage(pageId);

  const goToPage = useCallback((nextId: string | null) => {
    if (!nextId) return;
    setState((s) => ({ ...s, pageId: nextId }));
  }, []);

  const switchLanguage = useCallback((lang: string) => {
    setState((s) => ({ ...s, language: lang }));
  }, []);

  const shownTranscription = useMemo(
    () => (fontsReady ? transcription : null),
    [fontsReady, transcription]
  );

  return (
    <div className="reader">
      <header className="reader-header">
        <span className="title">{navigation.title}</span>
        <span className="folio" data-testid="folio">
          folio {page.folio}
        </span>
        <div className="nav-group" role="group" aria-label="pages">
          <button
            type="button"
            className="nav-btn"
            data-testid="prev-page"
            disabled={!page.prev}
            onClick={() => goToPage(page.prev)}
          >
            ‹ prev
          </button>
          <button
            type="button"
            className="nav-btn"
            data-testid="next-page"
            disabled={!page.next}
            onClick={() => goToPage(page.next)}
          >
            next ›
          </button>
        </div>
        <div className="nav-group" role="group" aria-label="languages">
          {navigation.languages.map((l) => (
            <button
              key={l.id}
              type="button"
              className={`nav-btn${l.id === language ? ' active' : ''}`}
              data-testid={`lang-${l.id}`}
              onClick={() => switchLanguage(l.id)}
            >
              {l.label}
            </button>
          ))}
        </div>
        <div className="nav-group" role="group" aria-label="view">
          <button
            type="button"
            className={`nav-btn${view === 'paragraphs' ? ' active' : ''}`}
            data-testid="view-paragraphs"
            onClick={() => setView('paragraphs')}
          >
            paragraphs
          </button>
          <button
            type="button"
            className={`nav-btn${view === 'continuous' ? ' active' : ''}`}
            data-testid="view-continuous"
            onClick={() => setView('continuous')}
          >
            continuous
          </button>
        </div>
      </header>
      <div className="reader-body">
        <ImagePane image={page.image} folio={page.folio} />
        <TranscriptionPane transcription={shownTranscription} language={language} view={view} />
      </div>
    </div>
  );
}
