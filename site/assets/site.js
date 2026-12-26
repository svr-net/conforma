// The Conforma website's one script: colours for the code, and the section being read marked in the
// menu. Without it every page reads the same, the code as plain text.
(function () {
  'use strict';

  // --- colours for code -------------------------------------------------------------------
  // Each language: its comments, its quotes, its words. A token is wrapped in a span; the text
  // itself is never changed.
  var words = function (list) {
    var set = Object.create(null);
    list.split(' ').forEach(function (w) { set[w] = true; });
    return set;
  };
  var languages = {
    conforma: {
      line: '//',
      quotes: '"',
      keywords: words('def let var if else while for in return match struct enum trait actor on state ' +
        'space quantum system math import as private const try await with fn export extern gate defcal ' +
        'box delay barrier measure reset break continue true false self Self ctrl negctrl inv'),
      units: true,
      types: true
    },
    c: {
      line: '//', block: true, quotes: '"\'',
      keywords: words('int long char void const unsigned signed double float bool return if else for while ' +
        'include struct sizeof size_t NULL static'),
      types: false
    },
    cpp: {
      line: '//', block: true, quotes: '"\'',
      keywords: words('int long char void const unsigned signed double float bool return if else for while ' +
        'include struct namespace std throw class template typename auto'),
      types: false
    },
    js: {
      line: '//', block: true, quotes: '"\'`',
      keywords: words('const let var function return if else for while new require then true false null ' +
        'undefined typeof'),
      types: false
    },
    sh: { line: '#', quotes: '"\'', keywords: words(''), types: false }
  };

  function span(kind, text) {
    var s = document.createElement('span');
    s.className = 'tok-' + kind;
    s.textContent = text;
    return s;
  }

  function isWordStart(c) { return /[A-Za-z_]/.test(c); }
  function isWord(c) { return /[A-Za-z0-9_]/.test(c); }
  function isDigit(c) { return c >= '0' && c <= '9'; }

  function colour(code, lang) {
    var text = code.textContent;
    var out = document.createDocumentFragment();
    var plain = '';
    var i = 0;
    var flush = function () {
      if (plain) {
        out.appendChild(document.createTextNode(plain));
        plain = '';
      }
    };
    var emit = function (kind, value) {
      flush();
      out.appendChild(span(kind, value));
    };
    while (i < text.length) {
      var c = text[i];
      var j;
      if (lang.line && text.substr(i, lang.line.length) === lang.line &&
          (lang.line !== '#' || i === 0 || /\s/.test(text[i - 1]))) {
        j = text.indexOf('\n', i);
        if (j < 0) j = text.length;
        emit('comment', text.slice(i, j));
        i = j;
      } else if (lang.block && text.substr(i, 2) === '/*') {
        j = text.indexOf('*/', i + 2);
        j = j < 0 ? text.length : j + 2;
        emit('comment', text.slice(i, j));
        i = j;
      } else if (lang.quotes.indexOf(c) >= 0) {
        j = i + 1;
        while (j < text.length && text[j] !== c && text[j] !== '\n') {
          j += text[j] === '\\' ? 2 : 1;
        }
        j = Math.min(j + 1, text.length);
        emit('string', text.slice(i, j));
        i = j;
      } else if (isDigit(c) && (i === 0 || !isWord(text[i - 1])) &&
                 !(lang === languages.sh && i > 0 && /[^\s=(,:]/.test(text[i - 1]))) {
        j = i;
        if (text.substr(i, 2) === '0x') {
          j += 2;
          while (j < text.length && /[0-9a-fA-F]/.test(text[j])) j++;
        } else {
          while (j < text.length && (isDigit(text[j]) || text[j] === '_')) j++;
          if (text[j] === '.' && isDigit(text[j + 1] || '')) {
            j++;
            while (j < text.length && isDigit(text[j])) j++;
          }
          if ((text[j] === 'e' || text[j] === 'E') && /[0-9+-]/.test(text[j + 1] || '')) {
            j += 2;
            while (j < text.length && isDigit(text[j])) j++;
          }
          if (lang.units) {
            var unit = /^(deg|rad|ns|us|ms|dt|s)(?![A-Za-z0-9_])/.exec(text.slice(j, j + 4));
            if (unit) j += unit[1].length;
          }
          if (lang === languages.js && text[j] === 'n') j++;
        }
        if (lang === languages.sh && /[A-Za-z0-9_.\/-]/.test(text[j] || ' ')) {
          plain += text.slice(i, j);  // part of a file name or a version, as conforma-0.8.0-linux
        } else {
          emit('number', text.slice(i, j));
        }
        i = j;
      } else if (isWordStart(c) && (i === 0 || !isWord(text[i - 1]))) {
        j = i + 1;
        while (j < text.length && isWord(text[j])) j++;
        var word = text.slice(i, j);
        if (lang.keywords[word]) {
          emit('keyword', word);
        } else if (text[j] === '(') {
          emit('function', word);
        } else if (lang.types && /^[A-Z]/.test(word)) {
          emit('type', word);
        } else {
          plain += word;
        }
        i = j;
      } else {
        plain += c;
        i++;
      }
    }
    flush();
    code.textContent = '';
    code.appendChild(out);
  }

  var blocks = document.querySelectorAll('pre[data-example] > code, pre[data-fragment] > code, pre[data-lang] > code');
  for (var k = 0; k < blocks.length; k++) {
    var pre = blocks[k].parentNode;
    var name = pre.hasAttribute('data-lang') ? pre.getAttribute('data-lang') : 'conforma';
    if (languages[name]) colour(blocks[k], languages[name]);
  }

  // --- the menu -----------------------------------------------------------------------------
  // The section being read is marked among the open page's sections, and kept in sight.
  var menu = document.getElementById('menu');
  var links = menu ? menu.querySelectorAll('.sections a') : [];
  var marked = null;
  function mark() {
    var now = links[0];
    for (var i = 0; i < links.length; i++) {
      var at = document.getElementById(links[i].getAttribute('href').slice(1));
      if (at && at.getBoundingClientRect().top < window.innerHeight / 3) now = links[i];
    }
    if (window.innerHeight + window.scrollY >= document.documentElement.scrollHeight - 2) now = links[links.length - 1];
    if (now === marked) return;
    if (marked) marked.removeAttribute('aria-current');
    marked = now;
    now.setAttribute('aria-current', 'true');
    var box = menu.getBoundingClientRect(), line = now.getBoundingClientRect();
    if (line.top < box.top + 40 || line.bottom > box.bottom - 40) menu.scrollTop += line.top - box.top - box.height / 2;
  }
  if (links.length) {
    mark();
    window.addEventListener('scroll', mark, { passive: true });
  }
  // On a narrow screen the menu lies over the page: a link in it closes it.
  if (menu && menu.hidePopover) menu.addEventListener('click', function (e) {
    if (e.target.closest('a') && menu.matches(':popover-open')) menu.hidePopover();
  });
})();
