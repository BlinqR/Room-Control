const TOPIC = 'room-control';  // must match MQTT_TOPIC in the sketch
const DAYS = ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'];
const TZS = [-720, -660, -600, -570, -540, -480, -420, -360, -300, -240, -210, -180, -120, -60,
  0, 60, 120, 180, 210, 240, 270, 300, 330, 345, 360, 390, 420, 480, 525, 540, 570,
  600, 630, 660, 720, 765, 780, 840];

const app = document.getElementById('app');
let client = null;
let connected = false;
let online = false;
let localMode = false;  // board switched remote access off
let state = null;
let log = [];
let editIdx = -1;
let loginError = '';

function $(id)
{
  return document.getElementById(id);
}

function fmt12(h, m)
{
  const p = h >= 12 ? 'PM' : 'AM';
  let h12 = h % 12;
  if (h12 == 0) h12 = 12;
  return h12 + ':' + (m < 10 ? '0' : '') + m + ' ' + p;
}

function tzLabel(mins)
{
  const a = Math.abs(mins);
  const hh = String(Math.floor(a / 60)).padStart(2, '0');
  const mm = String(a % 60).padStart(2, '0');
  return 'UTC' + (mins < 0 ? '-' : '+') + hh + ':' + mm;
}

// Same as findNextRoutine() on the board
function nextRoutine()
{
  if (!state || state.h == null) return null;
  const now = state.h * 60 + state.m;
  for (let off = 0; off <= 7; off++)
  {
    const wday = (state.day + off) % 7;
    let best = null;
    state.routines.forEach(function (r)
    {
      if (!r.en || !(r.days & (1 << wday))) return;
      const t = r.h * 60 + r.m;
      if (off == 0 && t <= now) return;
      if (!best || t < best.h * 60 + best.m) best = r;
    });
    if (best) return { r: best, off: off };
  }
  return null;
}

function send(cmd, extra)
{
  if (!connected) return;
  client.publish(TOPIC + '/cmd', JSON.stringify(Object.assign({ cmd: cmd }, extra || {})));
}

// ---------------- Login ----------------

function savedLogin()
{
  try
  {
    return JSON.parse(localStorage.getItem('rc-login'));
  }
  catch (e)
  {
    return null;
  }
}

function connect(login)
{
  client = mqtt.connect('wss://' + login.host + ':8084/mqtt', {
    username: login.user,
    password: login.pass,
    clientId: 'rc-web-' + Math.random().toString(16).slice(2, 10),
    reconnectPeriod: 3000
  });

  client.on('connect', function ()
  {
    connected = true;
    loginError = '';
    try
    {
      localStorage.setItem('rc-login', JSON.stringify(login));
    }
    catch (e)
    {
    }
    client.subscribe(TOPIC + '/state');
    client.subscribe(TOPIC + '/status');
    client.subscribe(TOPIC + '/log');
    render(true);
  });

  client.on('message', function (t, msg)
  {
    if (t == TOPIC + '/state') state = JSON.parse(msg.toString());
    if (t == TOPIC + '/status')
    {
      online = msg.toString() == 'online';
      localMode = msg.toString() == 'local';
    }
    if (t == TOPIC + '/log') log = JSON.parse(msg.toString());
    render(false);
  });

  client.on('close', function ()
  {
    connected = false;
    render(false);
  });

  client.on('error', function (e)
  {
    // 4/5 = bad login (MQTT 3.1.1), 134/135 = same on MQTT 5
    if ([4, 5, 134, 135].indexOf(e.code) >= 0) logout('Wrong username or password.');
  });
}

function logout(msg)
{
  if (client) client.end(true);
  client = null;
  connected = false;
  state = null;
  log = [];
  loginError = msg || '';
  try
  {
    localStorage.removeItem('rc-login');
  }
  catch (e)
  {
  }
  location.hash = '';
  render(true);
}

function loginView()
{
  const s = savedLogin() || {};
  app.innerHTML =
    "<div class='hero'><div><div class='hi'>Room Control</div><div class='sub'>Sign in to your broker</div></div></div>" +
    "<form class='card' id='lf'>" +
    "<div class='lbl' style='margin-top:0'>Broker address</div><input id='host' placeholder='xxxx.ala.eu-central-1.emqxsl.com' required>" +
    "<div class='lbl'>Username</div><input id='user' autocomplete='username' required>" +
    "<div class='lbl'>Password</div><input id='pass' type='password' autocomplete='current-password' required>" +
    "<div class='err'>" + loginError + "</div>" +
    "<button class='save full'>Sign in</button></form>";
  $('host').value = s.host || '';
  $('user').value = s.user || '';
  $('lf').onsubmit = function (ev)
  {
    ev.preventDefault();
    loginError = '';
    const host = $('host').value.trim().replace(/^\w+:\/\//, '').replace(/[:\/].*$/, '');
    connect({ host: host, user: $('user').value.trim(), pass: $('pass').value });
    app.innerHTML = "<p class='muted'>Connecting...</p>";
  };
}

// ---------------- Pages ----------------

function homeView()
{
  let html = "<div class='hero'><div><div class='hi'>Room Control</div><div class='sub'>";
  if (!connected) html += 'Connecting...';
  else if (localMode) html += 'Remote access is off on the board';
  else if (!online) html += 'Board offline';
  else if (state && state.h != null) html += DAYS[state.day] + ' &middot; ' + fmt12(state.h, state.m);
  else html += 'Time not synced';
  html += "</div></div><span class='dot" + (connected && online ? ' ok' : '') + "'></span></div>";

  if (!state)
  {
    app.innerHTML = html + "<p class='muted'>Waiting for the board...</p>" + footer();
    bindFooter();
    return;
  }

  if (state.active) html += "<a href='#lockdown' class='card banner'><span>Lockdown in progress</span><span>View &rsaquo;</span></a>";
  else if (state.result == 1 && !state.inRoom) html += "<a href='#lockdown' class='card banner'><span>Room locked</span><span>View &rsaquo;</span></a>";

  html += "<a href='#routines' class='card'><h3>Up next</h3>";
  const n = nextRoutine();
  if (n)
  {
    html += "<div class='rt'><span class='tm'>" + fmt12(n.r.h, n.r.m) + "</span><span class='tag " +
      (n.r.on ? "tOn'>Lights ON" : "tOff'>Lights OFF") + "</span></div><div class='sub'>";
    html += n.off == 0 ? 'Today' : n.off == 1 ? 'Tomorrow' : DAYS[(state.day + n.off) % 7];
    html += '</div>';
  }
  else if (state.h == null) html += "<div class='sub'>Waiting for time sync</div>";
  else html += "<div class='sub'>No upcoming routines</div>";
  html += '</a>';

  html += "<button id='lt' class='tile" + (state.light ? ' lit' : '') + "'><div><div class='tl'>Lights</div><div class='ts'>" +
    (state.light ? 'On' : 'Off') + "</div></div><span class='sw" + (state.light ? ' on' : '') + "'><i></i></span></button>";
  html += "<button id='ac' class='tile'><div><div class='tl'>Air conditioner</div><div class='ts'>Tap to toggle</div></div><span class='pill'>Toggle</span></button>";

  const active = state.routines.filter(function (r) { return r.en; }).length;
  html += "<div class='grid'><a href='#routines' class='tile'><div class='tl'>Routines</div><div class='ts'>" + active + " active</div></a>";
  html += "<a href='#time' class='tile'><div class='tl'>Time</div><div class='ts'>" + tzLabel(state.tz + (state.dst ? 60 : 0)) + '</div></a></div>';

  app.innerHTML = html + footer();
  $('lt').onclick = function () { send('lightToggle'); };
  $('ac').onclick = function () { send('acToggle'); };
  bindFooter();
}

function footer()
{
  return "<div class='foot' style='justify-content:space-between'><div style='display:flex;gap:8px'>" +
    "<button id='lo' class='ghost'>Log out</button><a href='#activity'><button class='ghost'>Activity</button></a></div>" +
    "<button id='ld' class='ghost'>Lockdown</button></div>";
}

function bindFooter()
{
  $('lo').onclick = function () { logout(); };
  $('ld').onclick = function ()
  {
    if (!confirm('Start lockdown?')) return;
    send('lockdown');
    location.hash = 'lockdown';
  };
}

// The form is built once per visit so typing isn't wiped by updates; only the list redraws
function routinesView(full)
{
  if (!state)
  {
    app.innerHTML = "<a href='#' class='back'>&lsaquo; Home</a><h2>Routines</h2><p class='muted'>Waiting for the board...</p>";
    return;
  }
  if (editIdx >= state.routines.length) editIdx = -1;

  if (full || !$('rf'))
  {
    const editing = editIdx >= 0;
    const r = editing ? state.routines[editIdx] : { h: 7, m: 0, on: 1, days: 0x7F };
    let html = "<a href='#' class='back'>&lsaquo; Home</a><h2>Routines</h2>";
    html += "<div class='card" + (editing ? ' editing' : '') + "' id='fc'><h3>" + (editing ? 'Edit routine' : 'Add routine') + '</h3>';
    html += "<form id='rf'><div class='row'><input type='time' id='rt' required value='" +
      String(r.h).padStart(2, '0') + ':' + String(r.m).padStart(2, '0') + "'>";
    html += "<select id='ra'><option value='1'" + (r.on ? ' selected' : '') + ">Lights on</option><option value='0'" +
      (r.on ? '' : ' selected') + '>Lights off</option></select></div>';
    html += "<div class='lbl'>Days</div><div class='days'>";
    for (let d = 0; d < 7; d++)
    {
      html += "<label><input type='checkbox' id='d" + d + "'" + (r.days & (1 << d) ? ' checked' : '') + '><span>' + DAYS[d] + '</span></label>';
    }
    html += '</div>';
    if (editing) html += "<div class='acts'><button type='button' id='rc'>Cancel</button><button class='save'>Save changes</button></div>";
    else html += "<button class='go full'>Add routine</button>";
    html += "<p class='muted' id='rmax' style='display:none'>Max routines reached (10). Delete one to add more.</p>";
    html += "</form></div><div id='rl'></div>";
    app.innerHTML = html;

    $('rf').onsubmit = function (ev)
    {
      ev.preventDefault();
      const t = $('rt').value.split(':');
      let days = 0;
      for (let d = 0; d < 7; d++)
      {
        if ($('d' + d).checked) days |= 1 << d;
      }
      const data = { h: +t[0], m: +t[1], on: +$('ra').value, days: days };
      if (editIdx >= 0)
      {
        data.i = editIdx;
        send('updateRoutine', data);
      }
      else
      {
        send('addRoutine', data);
      }
      editIdx = -1;
      routinesView(true);
    };
    if (editing) $('rc').onclick = function () { editIdx = -1; routinesView(true); };
  }

  // hide the add form when full (same limit as the board)
  if (editIdx < 0)
  {
    const full10 = state.routines.length >= 10;
    $('rmax').style.display = full10 ? 'block' : 'none';
    $('rf').querySelectorAll('.row,.lbl,.days,.go').forEach(function (e) { e.style.display = full10 ? 'none' : ''; });
  }

  let list = state.routines.length ? '' : "<p class='muted'>No routines yet.</p>";
  state.routines.forEach(function (r, i)
  {
    list += "<div class='card" + (r.en ? '' : ' dim') + (i == editIdx ? ' editing' : '') + "'><div class='rt'><span class='tm'>" +
      fmt12(r.h, r.m) + "</span><span class='tag " + (r.on ? "tOn'>Lights ON" : "tOff'>Lights OFF") + '</span></div>';
    list += "<div class='mini'>";
    for (let d = 0; d < 7; d++) list += (r.days & (1 << d) ? "<span class='a'>" : '<span>') + DAYS[d] + '</span>';
    list += "</div><div class='acts'><button class='save' data-a='edit' data-i='" + i + "'>Edit</button>" +
      "<button data-a='toggle' data-i='" + i + "'>" + (r.en ? 'Disable' : 'Enable') + '</button>' +
      "<button class='del' data-a='delete' data-i='" + i + "'>Delete</button></div></div>";
  });
  $('rl').innerHTML = list;
  $('rl').querySelectorAll('button').forEach(function (b)
  {
    b.onclick = function ()
    {
      const i = +b.dataset.i;
      if (b.dataset.a == 'edit')
      {
        editIdx = i;
        routinesView(true);
        scrollTo(0, 0);
      }
      else if (b.dataset.a == 'toggle') send('toggleRoutine', { i: i });
      else if (confirm('Delete this routine?')) send('deleteRoutine', { i: i });
    };
  });
}

function timeView(full)
{
  if (!state)
  {
    app.innerHTML = "<a href='#' class='back'>&lsaquo; Home</a><h2>Time</h2><p class='muted'>Waiting for the board...</p>";
    return;
  }

  if (full || !$('tf'))
  {
    let html = "<a href='#' class='back'>&lsaquo; Home</a><h2>Time</h2><div class='card' id='now'></div>";
    html += "<div class='card'><h3>Settings</h3><form id='tf'><div class='lbl' style='margin-top:0'>Timezone</div><select id='tz'>";
    TZS.forEach(function (z)
    {
      html += "<option value='" + z + "'" + (z == state.tz ? ' selected' : '') + '>' + tzLabel(z) + (z == 120 ? ' (Cairo)' : '') + '</option>';
    });
    html += "</select><label class='tog'><div><div class='tl' style='font-size:15px'>Daylight saving</div><div class='ts'>Adds 1 hour</div></div>";
    html += "<input type='checkbox' id='dst'" + (state.dst ? ' checked' : '') + "><span class='sw'><i></i></span></label>";
    html += "<button class='save full'>Save</button></form></div>";
    app.innerHTML = html;
    $('tf').onsubmit = function (ev)
    {
      ev.preventDefault();
      send('setTime', { tz: +$('tz').value, dst: $('dst').checked });
    };
  }

  let now = '<h3>Now</h3>';
  if (state.h != null) now += "<div class='tm'>" + fmt12(state.h, state.m) + "</div><div class='sub'>" + DAYS[state.day] + ' &middot; ';
  else now += "<div class='tm'>--:--</div><div class='sub'>Not synced yet &middot; ";
  $('now').innerHTML = now + tzLabel(state.tz + (state.dst ? 60 : 0)) + '</div>';
}

const ICONS = {
  lock: "<rect x='4' y='11' width='16' height='10' rx='2.5'/><path d='M8 11V7.5a4 4 0 0 1 8 0V11'/><path d='M12 15.5v1.5'/>",
  unlock: "<rect x='4' y='11' width='16' height='10' rx='2.5'/><path d='M8 11V7.5a4 4 0 0 1 7.7-1.5'/><path d='M12 15.5v1.5'/>",
  bulb: "<path d='M9 18h6'/><path d='M10 21h4'/><path d='M12 3a6 6 0 0 0-3.6 10.8c.6.5 1 1.2 1.1 2V16h5v-.2c.1-.8.5-1.5 1.1-2A6 6 0 0 0 12 3z'/>",
  x: "<circle cx='12' cy='12' r='9'/><path d='M9 9l6 6M15 9l-6 6'/>",
  idle: "<circle cx='12' cy='12' r='9'/><path d='M8 12h8'/>"
};

function icon(k, c)
{
  return "<div class='ico " + c + "'><svg viewBox='0 0 24 24' fill='none' stroke='currentColor' stroke-width='1.6' " +
    "stroke-linecap='round' stroke-linejoin='round'>" + ICONS[k] + '</svg></div>';
}

function lockdownView()
{
  let html = "<a href='#' class='back'>&lsaquo; Home</a><h2>Lockdown</h2><div class='card center'>";
  const s = state;
  let btn = "<a href='#'><button class='save full'>Return to home</button></a>";

  if (!s) html += "<p class='muted'>Waiting for the board...</p>";
  else if (s.active)
  {
    html += "<div class='big'>" + s.count + "</div><div class='st'>Leave the room</div><div class='sub'>Motion on 5 or 0 restarts the count.</div>";
    btn = "<button class='del full' id='cl'>Cancel lockdown</button>";
  }
  else if (s.result == 1 && !s.inRoom)
  {
    html += icon('lock', 'iAc') + "<div class='st'>Lockdown active</div><div class='sub'>Walk in or press the button to unlock.</div>";
    btn = "<button class='del full' id='dl'>Deactivate lockdown</button>" + btn;
  }
  else if (s.result == 1) html += icon('bulb', 'iOk') + "<div class='st'>Welcome back</div><div class='sub'>Someone came back in, lights are on.</div>";
  else if (s.result == 3) html += icon('unlock', 'iOk2') + "<div class='st'>Lockdown deactivated</div><div class='sub'>Lights are back on.</div>";
  else if (s.result == 2) html += icon('x', 'iBad') + "<div class='st'>Lockdown cancelled</div><div class='sub'>Lights are back on.</div>";
  else html += icon('idle', 'iMu') + "<div class='st'>No lockdown</div><div class='sub'>Start one from the home page.</div>";

  app.innerHTML = html + btn + '</div>';
  if ($('cl')) $('cl').onclick = function () { send('cancelLockdown'); };
  if ($('dl')) $('dl').onclick = function () { send('deactivateLockdown'); };
}

function activityView()
{
  let html = "<a href='#' class='back'>&lsaquo; Home</a><h2>Activity</h2><div class='card'>";
  if (!log.length) html += "<p class='muted'>Nothing yet.</p>";
  log.forEach(function (e)
  {
    html += "<div class='lg'><div class='sub'>" + e.t + '</div><div>' + e.m + '</div></div>';
  });
  app.innerHTML = html + "</div><p class='muted' style='font-size:12px'>Last 40 events. Cleared when the board restarts.</p>";
}

// full = the page changed, so rebuild forms too
function render(full)
{
  if (!client)
  {
    loginView();
    return;
  }
  const page = location.hash.slice(1);
  if (page == 'routines') routinesView(full);
  else if (page == 'time') timeView(full);
  else if (page == 'lockdown') lockdownView();
  else if (page == 'activity') activityView();
  else homeView();
}

window.onhashchange = function ()
{
  editIdx = -1;
  render(true);
  scrollTo(0, 0);
};

const login = savedLogin();
if (login) connect(login);
render(true);
