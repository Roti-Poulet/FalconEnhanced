import type { MouseEvent as ReactMouseEvent } from 'react';
import { call } from '../bridge';
import { Cross, Minus } from '../icons';

/**
 * The window has no system title bar: this is it. It is a drag strip over the window with the two window buttons on the right (the page's
 * sidebar draws the brand). The empty parts drag the window (the browser reports them to Windows through `app-region: drag`; where the
 * runtime cannot, a mouse press on them asks the launcher to start the drag), the buttons on it do not.
 */
export function TitleBar() {
  const startDrag = (event: ReactMouseEvent) => {
    if (event.button === 0 && (event.target as HTMLElement).closest('.no-drag') === null) void call('startDrag');
  };
  return (
    <header className="titlebar" onMouseDown={startDrag}>
      <div className="win-controls no-drag">
        <button className="win-btn" aria-label="Minimize" title="Minimize" onClick={() => void call('minimize')}>
          <Minus size={14} />
        </button>
        <button className="win-btn close" aria-label="Close" title="Close" onClick={() => void call('close')}>
          <Cross size={14} />
        </button>
      </div>
    </header>
  );
}
