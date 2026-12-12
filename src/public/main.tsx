import { StrictMode } from 'react';
import { createRoot } from 'react-dom/client';
import '../styles/app.css';
import { PublicApp } from './PublicApp';

const rootElement = document.getElementById('root');
if (!rootElement) {
  throw new Error('Missing #root');
}

createRoot(rootElement).render(
  <StrictMode>
    <PublicApp />
  </StrictMode>
);
