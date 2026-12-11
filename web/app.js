function formatUtc(unixSec) {
  const d = new Date(unixSec * 1000);
  return d.toISOString().replace('T', ' ').slice(0, 19) + ' UTC';
}

function toDatetimeLocalUtc(unixSec) {
  const d = new Date(unixSec * 1000);
  return d.toISOString().slice(0, 19);
}

function parseDatetimeLocalUtc(str) {
  if (!str) return null;
  const iso = str.length === 16 ? str + ':00Z' : str + 'Z';
  const ms = Date.parse(iso);
  return isNaN(ms) ? null : Math.floor(ms / 1000);
}

async function updateCurrent() {
  try {
    const res = await fetch('/api/current');
    const data = await res.json();

    const tempEl = document.getElementById('current-temp');
    const timeEl = document.getElementById('current-time');
    const badgeEl = document.getElementById('status-badge');
    const statusText = document.getElementById('status-text');

    if (!res.ok || data.temperature === undefined || data.temperature === null) {
      tempEl.textContent = '-- °C';
      timeEl.textContent = data.error || 'Измерений пока нет';
      badgeEl.classList.add('stale');
      statusText.textContent = 'Нет данных';
      return;
    }

    tempEl.textContent = `${Number(data.temperature).toFixed(2)} °C`;
    timeEl.textContent = `Замер: ${formatUtc(data.measured_at)}`;

    if (data.stale) {
      badgeEl.classList.add('stale');
      statusText.textContent = 'Данные устарели (>10 с)';
    } else {
      badgeEl.classList.remove('stale');
      statusText.textContent = 'Датчик активен';
    }
  } catch (e) {
    document.getElementById('status-text').textContent = 'Сервер недоступен';
    document.getElementById('status-badge').classList.add('stale');
  }
}

function applyPreset(secondsBack, step) {
  const nowSec = Math.floor(Date.now() / 1000) + 2;
  const fromSec = nowSec - secondsBack;

  document.getElementById('step').value = step;
  document.getElementById('from-input').value = toDatetimeLocalUtc(fromSec);
  document.getElementById('to-input').value = toDatetimeLocalUtc(nowSec);
  loadHistory();
}

function drawChart(points) {
  const canvas = document.getElementById('chart');
  const dpr = window.devicePixelRatio || 1;
  const rect = canvas.getBoundingClientRect();
  canvas.width = rect.width * dpr;
  canvas.height = rect.height * dpr;

  const ctx = canvas.getContext('2d');
  ctx.scale(dpr, dpr);
  const w = rect.width;
  const h = rect.height;

  ctx.clearRect(0, 0, w, h);

  if (!points.length) {
    ctx.fillStyle = '#94a3b8';
    ctx.font = '14px system-ui';
    ctx.fillText('Нет данных для построения графика', 20, h / 2);
    return;
  }

  const pad = { top: 20, right: 20, bottom: 28, left: 48 };
  const plotW = w - pad.left - pad.right;
  const plotH = h - pad.top - pad.bottom;

  const vals = points.map(p => p.val);
  let minV = Math.min(...vals);
  let maxV = Math.max(...vals);
  if (minV === maxV) { minV -= 1; maxV += 1; }

  // Сетка по Y
  ctx.strokeStyle = '#1e293b';
  ctx.fillStyle = '#94a3b8';
  ctx.font = '11px system-ui';
  ctx.lineWidth = 1;

  for (let i = 0; i <= 4; i++) {
    const y = pad.top + (plotH * i) / 4;
    const v = maxV - ((maxV - minV) * i) / 4;
    ctx.beginPath();
    ctx.moveTo(pad.left, y);
    ctx.lineTo(w - pad.right, y);
    ctx.stroke();
    ctx.fillText(v.toFixed(1) + '°', 6, y + 4);
  }

  // Линия графика
  ctx.strokeStyle = '#38bdf8';
  ctx.lineWidth = 2;
  ctx.beginPath();

  points.forEach((p, idx) => {
    const x = pad.left + (points.length === 1 ? plotW / 2 : (plotW * idx) / (points.length - 1));
    const y = pad.top + plotH - ((p.val - minV) / (maxV - minV)) * plotH;
    if (idx === 0) ctx.moveTo(x, y);
    else ctx.lineTo(x, y);
  });
  ctx.stroke();

  // Точки
  ctx.fillStyle = '#38bdf8';
  points.forEach((p, idx) => {
    const x = pad.left + (points.length === 1 ? plotW / 2 : (plotW * idx) / (points.length - 1));
    const y = pad.top + plotH - ((p.val - minV) / (maxV - minV)) * plotH;
    ctx.beginPath();
    ctx.arc(x, y, points.length > 80 ? 1.5 : 3, 0, Math.PI * 2);
    ctx.fill();
  });
}

async function loadHistory() {
  const errBox = document.getElementById('error-box');
  errBox.textContent = '';

  const step = document.getElementById('step').value;
  const fromSec = parseDatetimeLocalUtc(document.getElementById('from-input').value);
  const toSec = parseDatetimeLocalUtc(document.getElementById('to-input').value);

  if (fromSec === null || toSec === null) {
    errBox.textContent = 'Укажите корректные даты От и До';
    return;
  }

  try {
    const url = `/api/history?from=${fromSec}&to=${toSec}&step=${encodeURIComponent(step)}`;
    const res = await fetch(url);
    const data = await res.json();

    if (!res.ok) {
      errBox.textContent = `Ошибка сервера (${res.status}): ${data.error || 'неверный запрос'}`;
      return;
    }

    const rawRows = data.items || data.rows || data.measurements || [];
    const points = rawRows.map(r => ({
      ts: r.measured_at ?? r.timestamp ?? r.bucket_start ?? r.time ?? 0,
      val: Number(r.temperature ?? r.avg ?? r.value ?? 0)
    }));

    // Статистика
    document.getElementById('stat-count').textContent = points.length;
    if (points.length > 0) {
      const vals = points.map(p => p.val);
      const avg = data.average !== undefined && data.average !== null
        ? Number(data.average)
        : vals.reduce((a, b) => a + b, 0) / vals.length;

      document.getElementById('stat-avg').textContent = `${avg.toFixed(2)} °C`;
      document.getElementById('stat-min').textContent = `${Math.min(...vals).toFixed(2)} °C`;
      document.getElementById('stat-max').textContent = `${Math.max(...vals).toFixed(2)} °C`;
    } else {
      document.getElementById('stat-avg').textContent = '—';
      document.getElementById('stat-min').textContent = '—';
      document.getElementById('stat-max').textContent = '—';
    }

    // Таблица (свежие сверху)
    const tbody = document.getElementById('history-body');
    if (points.length === 0) {
      tbody.innerHTML = '<tr><td colspan="2" class="muted">За выбранный интервал записей нет</td></tr>';
    } else {
      const reversed = [...points].reverse();
      tbody.innerHTML = reversed.map(p =>
        `<tr><td>${formatUtc(p.ts)}</td><td><b>${p.val.toFixed(2)} °C</b></td></tr>`
      ).join('');
    }

    drawChart(points);
  } catch (e) {
    errBox.textContent = 'Ошибка соединения при загрузке истории';
  }
}

// Автозапуск при открытии страницы
updateCurrent();
setInterval(updateCurrent, 2000);
applyPreset(5 * 60, 'raw');