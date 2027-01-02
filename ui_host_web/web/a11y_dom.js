// DOM mirror of the accessibility tree (ui_core.a11y.pack_wire): one element per node, nested
// as the tree is, carrying the ARIA role and states a screen reader needs. The elements are
// invisible and take no pointer events; the canvas stays the thing the user sees and focuses.

// ui_core.a11y.A11Y_NODE_WORDS.
export const A11Y_WORDS = 23;

// ui_core.a11y.A11Y_FLAG_*.
export const FLAG = {
  FOCUSED: 1,
  DISABLED: 2,
  CHECKABLE: 4,
  CHECKED: 8,
  MIXED: 16,
  SELECTABLE: 32,
  SELECTED: 64,
  EXPANDABLE: 128,
  EXPANDED: 256,
  TOGGLE: 512,
  PRESSED: 1024,
  POPUP: 2048,
  MODAL: 4096,
  READ_ONLY: 8192,
  MULTILINE: 16384,
  RANGE: 32768,
  VERTICAL: 65536,
  CLICKABLE: 131072,
  INCREMENT: 262144,
  DECREMENT: 524288,
};

// ui_core.a11y.role_to_u32 numbers.
export const ROLE = {
  WINDOW: 0, GROUP: 1, BUTTON: 2, LABEL: 3, TEXT_INPUT: 4, SCROLL_VIEW: 5, IMAGE: 6, DIALOG: 7,
  CHECKBOX: 8, SWITCH: 9, RADIO: 10, RADIO_GROUP: 11, SLIDER: 12, SPIN_BUTTON: 13,
  PROGRESS_BAR: 14, COMBO_BOX: 15, LIST_BOX: 16, OPTION: 17, MENU: 18, MENU_BAR: 19,
  MENU_ITEM: 20, MENU_ITEM_CHECKBOX: 21, MENU_ITEM_RADIO: 22, TAB_LIST: 23, TAB: 24,
  TAB_PANEL: 25, TREE: 26, TREE_ITEM: 27, TABLE: 28, ROW: 29, CELL: 30, COLUMN_HEADER: 31,
  LIST: 32, LIST_ITEM: 33, TOOLBAR: 34, SEPARATOR: 35, TOOLTIP: 36, ALERT: 37, STATUS: 38,
  HEADING: 39, LINK: 40,
};

// ARIA role per role number. A label has none: it is plain text. A table is a grid, since its
// rows and cells can be selected and moved through with the keyboard.
export const ARIA_ROLES = [
  'group', 'group', 'button', null, 'textbox', 'group', 'img', 'dialog',
  'checkbox', 'switch', 'radio', 'radiogroup', 'slider', 'spinbutton',
  'progressbar', 'combobox', 'listbox', 'option', 'menu', 'menubar',
  'menuitem', 'menuitemcheckbox', 'menuitemradio', 'tablist', 'tab',
  'tabpanel', 'tree', 'treeitem', 'grid', 'row', 'gridcell', 'columnheader',
  'list', 'listitem', 'toolbar', 'separator', 'tooltip', 'alert', 'status',
  'heading', 'link',
];

// Every attribute the mirror manages; one a node does not have is removed from its element.
export const MANAGED_ATTRS = [
  'role', 'aria-label', 'aria-description', 'aria-checked', 'aria-selected', 'aria-expanded',
  'aria-pressed', 'aria-disabled', 'aria-haspopup', 'aria-modal', 'aria-readonly',
  'aria-multiline', 'aria-orientation', 'aria-valuenow', 'aria-valuemin', 'aria-valuemax',
  'aria-valuetext', 'aria-level', 'aria-posinset', 'aria-setsize', 'aria-rowindex',
  'aria-colindex', 'aria-rowcount', 'aria-colcount',
];

const utf8Dec = new TextDecoder('utf-8');

// Decodes the wire into nodes with `parent` (index or -1) and `children` (indices), using the
// pre-order child counts.
export function decodeA11yNodes(bytes, utf8) {
  const words = new Uint32Array(bytes.buffer, bytes.byteOffset, bytes.byteLength >> 2);
  const fwords = new Float32Array(bytes.buffer, bytes.byteOffset, bytes.byteLength >> 2);
  const count = (words.length / A11Y_WORDS) | 0;
  const text = (off, len) => (len > 0 ? utf8Dec.decode(utf8.subarray(off, off + len)) : '');
  const nodes = [];
  const open = []; // [node index, children still to come]
  for (let i = 0; i < count; i++) {
    const b = i * A11Y_WORDS;
    while (open.length > 0 && open[open.length - 1][1] === 0) open.pop();
    let parent = -1;
    if (open.length > 0) {
      const top = open[open.length - 1];
      parent = top[0];
      top[1] -= 1;
      nodes[parent].children.push(i);
    }
    nodes.push({
      id: words[b],
      role: words[b + 1],
      flags: words[b + 2],
      x: fwords[b + 3],
      y: fwords[b + 4],
      w: fwords[b + 5],
      h: fwords[b + 6],
      label: text(words[b + 7], words[b + 8]),
      value: text(words[b + 9], words[b + 10]),
      now: fwords[b + 12],
      min: fwords[b + 13],
      max: fwords[b + 14],
      level: words[b + 15],
      pos: words[b + 16],
      count: words[b + 17],
      selAnchor: words[b + 18],
      selFocus: words[b + 19],
      incarnation: words[b + 20],
      revision: [words[b + 21], words[b + 22]],
      parent,
      children: [],
    });
    if (words[b + 11] > 0) open.push([i, words[b + 11]]);
  }
  return nodes;
}

function nearest(nodes, from, role) {
  for (let p = nodes[from].parent; p >= 0; p = nodes[p].parent) {
    if (nodes[p].role === role) return p;
  }
  return -1;
}

// The attributes and text of every node's element: `attrs[i]` maps attribute name to value,
// `texts[i]` is the element's own text or null when it has none.
//
// Position (SemPos): a row's is its row number (aria-rowindex) and its count the table's row
// count; a cell's or column header's is its column (aria-colindex) and its count the table's
// column count; anything else is aria-posinset / aria-setsize.
export function a11yAttributes(nodes) {
  const attrs = nodes.map(() => ({}));
  const texts = nodes.map(() => null);
  for (let i = 0; i < nodes.length; i++) {
    const n = nodes[i];
    const a = attrs[i];
    const f = n.flags;
    const role = ARIA_ROLES[n.role] === undefined ? 'group' : ARIA_ROLES[n.role];
    if (role) a.role = role;

    if (n.role === ROLE.LABEL) {
      texts[i] = n.label;
    } else if (n.label) {
      a['aria-label'] = n.label;
    }
    if (f & FLAG.RANGE) {
      a['aria-valuenow'] = String(n.now);
      a['aria-valuemin'] = String(n.min);
      a['aria-valuemax'] = String(n.max);
      if (n.value) a['aria-valuetext'] = n.value;
    } else if (n.role === ROLE.TEXT_INPUT) {
      // The value of a textbox that is not a form control is its text.
      texts[i] = n.value;
    } else if (n.value && n.role !== ROLE.LABEL) {
      // A select-only combo box and the like show their value as their text; a node that
      // holds other nodes carries it as its description instead.
      if (n.children.length === 0) texts[i] = n.value;
      else a['aria-description'] = n.value;
    }

    if (f & FLAG.CHECKABLE) {
      a['aria-checked'] = (f & FLAG.MIXED) ? 'mixed' : ((f & FLAG.CHECKED) ? 'true' : 'false');
    }
    if (f & FLAG.SELECTABLE) a['aria-selected'] = (f & FLAG.SELECTED) ? 'true' : 'false';
    if (f & FLAG.EXPANDABLE) a['aria-expanded'] = (f & FLAG.EXPANDED) ? 'true' : 'false';
    if (f & FLAG.TOGGLE) a['aria-pressed'] = (f & FLAG.PRESSED) ? 'true' : 'false';
    if (f & FLAG.DISABLED) a['aria-disabled'] = 'true';
    if (f & FLAG.POPUP) a['aria-haspopup'] = n.role === ROLE.COMBO_BOX ? 'listbox' : 'menu';
    if (f & FLAG.MODAL) a['aria-modal'] = 'true';
    if (f & FLAG.READ_ONLY) a['aria-readonly'] = 'true';
    if ((f & FLAG.MULTILINE) && n.role === ROLE.TEXT_INPUT) a['aria-multiline'] = 'true';
    if (f & FLAG.VERTICAL) a['aria-orientation'] = 'vertical';
    if (n.level > 0) a['aria-level'] = String(n.level);

    if (n.pos > 0 || n.count > 0) {
      const isRow = n.role === ROLE.ROW;
      const isCell = n.role === ROLE.CELL || n.role === ROLE.COLUMN_HEADER;
      const table = (isRow || isCell) ? nearest(nodes, i, ROLE.TABLE) : -1;
      if (isRow && table >= 0) {
        if (n.pos > 0) a['aria-rowindex'] = String(n.pos);
        if (n.count > 0) attrs[table]['aria-rowcount'] = String(n.count);
      } else if (isCell && table >= 0) {
        if (n.pos > 0) a['aria-colindex'] = String(n.pos);
        if (n.count > 0) attrs[table]['aria-colcount'] = String(n.count);
      } else {
        if (n.pos > 0) a['aria-posinset'] = String(n.pos);
        if (n.count > 0) a['aria-setsize'] = String(n.count);
      }
    }
  }
  return { attrs, texts };
}

// mirror root -> { elements: Map(`id:incarnation` -> element), prefix }
const STATE = new WeakMap();
let nextMirror = 0;

export function clearA11yDom(rootEl, focusOwners) {
  const st = STATE.get(rootEl);
  if (!st) return;
  STATE.delete(rootEl);
  st.listeners.abort();
  for (const el of st.elements.values()) el.remove();
  for (const owner of focusOwners) {
    owner?.removeAttribute('aria-activedescendant');
    owner?.removeAttribute('aria-owns');
  }
}

// A later node in the slot `id` is another control, so it never inherits an element.
function identity(n) {
  return `${n.id}-${n.incarnation}`;
}

// Brings the mirror under `rootEl` in line with the frame's tree. An element lives as long as
// its node does and is updated in place, so a screen reader keeps its position.
//
// Focus: the canvas (or the hidden IME field while text is typed) keeps the real DOM focus,
// since key events come from there. `focusOwners` get aria-activedescendant naming the
// focused node's element, and the first owns the mirror (aria-owns) so that the reference is
// to one of its own descendants; a screen reader then announces the node as focused.
function syncFocusOwners(rootEl, st, focusOwners, imeActive, doc) {
  let activeOwner = null;
  for (const owner of focusOwners) {
    if (owner && doc && doc.activeElement === owner) {
      activeOwner = owner;
      break;
    }
  }
  if (!activeOwner) {
    activeOwner = (imeActive && focusOwners[1]) || focusOwners[0] || null;
  }
  for (const owner of focusOwners) {
    if (!owner) continue;
    if (owner === activeOwner) {
      if (owner.getAttribute('aria-owns') !== rootEl.id) {
        owner.setAttribute('aria-owns', rootEl.id);
      }
      if (st.focusedEl) {
        if (owner.getAttribute('aria-activedescendant') !== st.focusedEl.id) {
          owner.setAttribute('aria-activedescendant', st.focusedEl.id);
        }
      } else if (owner.getAttribute('aria-activedescendant') !== null) {
        owner.removeAttribute('aria-activedescendant');
      }
    } else {
      if (owner.getAttribute('aria-owns') !== null) owner.removeAttribute('aria-owns');
      if (owner.getAttribute('aria-activedescendant') !== null) {
        owner.removeAttribute('aria-activedescendant');
      }
    }
  }
}

export function syncA11yDom(rootEl, frame, onActivateNode, focusOwners = [], doc = globalThis.document) {
  if (!rootEl) return;
  if (!frame.a11y_dirty) {
    const st = STATE.get(rootEl);
    if (st) syncFocusOwners(rootEl, st, focusOwners, Boolean(frame.ime_active), doc);
    return;
  }
  let st = STATE.get(rootEl);
  if (!st) {
    st = { elements: new Map(), prefix: `hirsel-a11y-${nextMirror++}-`, listeners: new AbortController(), focusedEl: null };
    STATE.set(rootEl, st);
    if (!rootEl.id) rootEl.id = `${st.prefix}root`;
  }
  const nodes = decodeA11yNodes(frame.a11y_nodes_le, frame.a11y_utf8);
  const { attrs, texts } = a11yAttributes(nodes);

  const seen = new Set();
  const els = new Array(nodes.length);
  for (let i = 0; i < nodes.length; i++) {
    const n = nodes[i];
    const who = identity(n);
    let el = st.elements.get(who);
    if (!el || seen.has(who)) {
      el = doc.createElement(n.role === ROLE.SLIDER ? 'input' : 'div');
      if (n.role === ROLE.SLIDER) {
        el.type = 'range';
        el.tabIndex = -1;
        el.step = 'any';
        el.addEventListener('input', () => {
          const cur = el.hirselNode;
          if (!cur || cur.flags & (FLAG.DISABLED | FLAG.READ_ONLY)) return;
          onActivateNode(cur, 0, el.valueAsNumber);
        }, { signal: st.listeners.signal });
        el.addEventListener('keydown', (ev) => {
          const cur = el.hirselNode;
          if (!cur || cur.flags & (FLAG.DISABLED | FLAG.READ_ONLY)) return;
          const up = ev.key === 'ArrowUp' || ev.key === 'ArrowRight';
          const down = ev.key === 'ArrowDown' || ev.key === 'ArrowLeft';
          if (!up && !down) return;
          ev.preventDefault();
          ev.stopPropagation();
          if (cur.flags & (up ? FLAG.INCREMENT : FLAG.DECREMENT)) onActivateNode(cur, up ? 1 : 2);
        }, { signal: st.listeners.signal });
      }
      el.id = st.prefix + who;
      el.style.position = 'absolute';
      el.addEventListener('click', (ev) => {
        const cur = el.hirselNode;
        if (st.listeners.signal.aborted || !cur || (cur.flags & FLAG.DISABLED)) return;
        if (!(cur.flags & FLAG.CLICKABLE) && cur.role !== ROLE.TEXT_INPUT) return;
        ev.preventDefault();
        ev.stopPropagation();
        onActivateNode(cur);
      }, { signal: st.listeners.signal });
      st.elements.set(who, el);
    }
    seen.add(who);
    els[i] = el;
    el.hirselNode = n;
    if (n.role === ROLE.SLIDER) {
      el.min = String(n.min);
      el.max = String(n.max);
      el.value = String(n.now);
      el.disabled = !!(n.flags & (FLAG.DISABLED | FLAG.READ_ONLY));
    }

    const a = attrs[i];
    for (const name of MANAGED_ATTRS) {
      const want = a[name];
      if (want === undefined) {
        if (el.getAttribute(name) !== null) el.removeAttribute(name);
      } else if (el.getAttribute(name) !== want) {
        el.setAttribute(name, want);
      }
    }
    // Only an element without children has text of its own. One that lost its children drops
    // their elements first (any still in use are put back under their new parent below).
    if (n.children.length === 0) {
      while (el.children.length > 0) el.children[el.children.length - 1].remove();
      const want = texts[i] === null ? '' : texts[i];
      if (el.textContent !== want) el.textContent = want;
    }

    // Bounds are window points; an element is placed relative to its parent's element.
    const px = n.parent >= 0 ? nodes[n.parent].x : 0;
    const py = n.parent >= 0 ? nodes[n.parent].y : 0;
    el.style.left = `${n.x - px}px`;
    el.style.top = `${n.y - py}px`;
    el.style.width = `${Math.max(n.w, 0)}px`;
    el.style.height = `${Math.max(n.h, 0)}px`;
  }

  // Put each element under its parent, in order, moving only those that are out of place.
  const place = (parentEl, kids) => {
    if (parentEl.childNodes) {
      for (let i = parentEl.childNodes.length - 1; i >= 0; i--) {
        const node = parentEl.childNodes[i];
        if (node.nodeType !== 1) {
          if (typeof parentEl.removeChild === 'function') parentEl.removeChild(node);
          else node.remove();
        }
      }
    }
    for (let k = 0; k < kids.length; k++) {
      const el = kids[k];
      const at = parentEl.children[k];
      if (at !== el) parentEl.insertBefore(el, at || null);
    }
    while (parentEl.children.length > kids.length) {
      parentEl.children[parentEl.children.length - 1].remove();
    }
  };
  const top = [];
  for (let i = 0; i < nodes.length; i++) {
    if (nodes[i].parent < 0) top.push(els[i]);
  }
  place(rootEl, top);
  for (let i = 0; i < nodes.length; i++) {
    if (nodes[i].children.length > 0) place(els[i], nodes[i].children.map((c) => els[c]));
  }
  for (const who of Array.from(st.elements.keys())) {
    if (!seen.has(who)) st.elements.delete(who);
  }

  st.focusedEl = els[nodes.findIndex((n) => n.id === frame.a11y_focused_id)] || null;
  syncFocusOwners(rootEl, st, focusOwners, Boolean(frame.ime_active), doc);
}
