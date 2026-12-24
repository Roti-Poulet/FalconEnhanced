import { useEffect, useRef, useState } from 'react';
import type { ReactNode } from 'react';
import { call } from '../bridge';
import { dashedUuid } from '../format';
import { Box, Check, Copy, Gear, HomeIcon, SignOut, Sparkles, Terminal } from '../icons';
import { falconLogo } from '../logo';
import type { Account } from '../types';
import { Avatar } from './Avatar';

export type Page = 'home' | 'mods' | 'shaders' | 'logs' | 'settings';

function NavButton({ label, active, onClick, children }: { label: string; active: boolean; onClick: () => void; children: ReactNode }) {
  return (
    <button className={`nav-btn ${active ? 'active' : ''}`} aria-current={active ? 'page' : undefined} onClick={onClick}>
      {children}
      <span className="nav-label">{label}</span>
    </button>
  );
}

function AccountMenu({ account }: { account: Account }) {
  const [open, setOpen] = useState(false);
  const [copied, setCopied] = useState(false);
  const root = useRef<HTMLDivElement>(null);

  useEffect(() => {
    if (!open) return;
    const close = (event: MouseEvent) => {
      if (root.current && !root.current.contains(event.target as Node)) setOpen(false);
    };
    const escape = (event: KeyboardEvent) => {
      if (event.key === 'Escape') setOpen(false);
    };
    window.addEventListener('mousedown', close);
    window.addEventListener('keydown', escape);
    return () => {
      window.removeEventListener('mousedown', close);
      window.removeEventListener('keydown', escape);
    };
  }, [open]);

  return (
    <div className="account-menu" ref={root}>
      <button className={`avatar-btn ${open ? 'open' : ''}`} aria-label="Account" aria-expanded={open} onClick={() => setOpen((v) => !v)}>
        <Avatar name={account.name} avatar={account.avatar} size={32} />
        <span className="avatar-name">{account.name}</span>
      </button>
      {open && (
        <div className="popover" role="menu">
          <div className="popover-head">
            <Avatar name={account.name} avatar={account.avatar} size={40} />
            <div className="popover-who">
              <strong>{account.name}</strong>
              <span>Minecraft: Java Edition</span>
            </div>
          </div>
          <button
            className="popover-item"
            role="menuitem"
            onClick={() => {
              if (navigator.clipboard?.writeText) void navigator.clipboard.writeText(dashedUuid(account.uuid)).catch(() => undefined);
              setCopied(true);
              window.setTimeout(() => setCopied(false), 1600);
            }}
          >
            {copied ? <Check size={15} /> : <Copy size={15} />} {copied ? 'Copied' : 'Copy account ID'}
          </button>
          <button
            className="popover-item danger"
            role="menuitem"
            onClick={() => {
              setOpen(false);
              void call('signOut');
            }}
          >
            <SignOut size={15} /> Sign out
          </button>
        </div>
      )}
    </div>
  );
}

export function Sidebar({ page, onPage, account, running }: { page: Page; onPage: (page: Page) => void; account: Account | null; running: boolean }) {
  return (
    <nav className="sidebar" aria-label="Main">
      <div className="sidebar-mark">
        <img src={falconLogo} alt="" width={30} height={30} draggable={false} />
        <span>Falcon</span>
      </div>
      <div className="sidebar-group">
        <NavButton label={running ? 'Playing' : 'Home'} active={page === 'home'} onClick={() => onPage('home')}>
          <HomeIcon size={18} />
          {running && <span className="nav-live" aria-label="Falcon is running" />}
        </NavButton>
        <NavButton label="Mods" active={page === 'mods'} onClick={() => onPage('mods')}>
          <Box size={18} />
        </NavButton>
        <NavButton label="Shaders" active={page === 'shaders'} onClick={() => onPage('shaders')}>
          <Sparkles size={18} />
        </NavButton>
        <NavButton label="Logs" active={page === 'logs'} onClick={() => onPage('logs')}>
          <Terminal size={18} />
        </NavButton>
      </div>
      <div className="sidebar-group sidebar-foot">
        <NavButton label="Settings" active={page === 'settings'} onClick={() => onPage('settings')}>
          <Gear size={18} />
        </NavButton>
        {account && account.hasProfile && <AccountMenu account={account} />}
      </div>
    </nav>
  );
}
