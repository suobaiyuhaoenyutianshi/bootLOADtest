(function () {
  var el = document.getElementById('chart-memory');
  if (!el || typeof echarts === 'undefined') return;

  var style = getComputedStyle(document.documentElement);
  var accent = style.getPropertyValue('--accent').trim();
  var accent2 = style.getPropertyValue('--accent2').trim();
  var ink = style.getPropertyValue('--ink').trim();
  var muted = style.getPropertyValue('--muted').trim();
  var rule = style.getPropertyValue('--rule').trim();

  var chart = echarts.init(el, null, { renderer: 'svg' });
  chart.setOption({
    animation: false,
    tooltip: {
      trigger: 'axis',
      axisPointer: { type: 'shadow' },
      appendToBody: true,
      valueFormatter: function (v) { return v + '%'; }
    },
    grid: { left: 116, right: 74, top: 18, bottom: 30 },
    xAxis: {
      type: 'value',
      max: 100,
      axisLabel: { color: muted, formatter: '{value}%' },
      splitLine: { lineStyle: { color: rule } },
      axisLine: { lineStyle: { color: rule } }
    },
    yAxis: {
      type: 'category',
      data: ['RAM 48 KB', 'Flash 256 KB'],
      axisLabel: { color: ink, fontSize: 12 },
      axisLine: { lineStyle: { color: rule } },
      axisTick: { show: false }
    },
    series: [{
      name: '占用率',
      type: 'bar',
      barWidth: 22,
      data: [
        { value: 92.9, itemStyle: { color: accent2, borderRadius: [0, 4, 4, 0] } },
        { value: 39.0, itemStyle: { color: accent, borderRadius: [0, 4, 4, 0] } }
      ],
      label: {
        show: true,
        position: 'right',
        color: ink,
        fontSize: 12,
        formatter: function (p) {
          return p.dataIndex === 0 ? '92.9%（44.6 KB）' : '39.0%（99.9 KB）';
        }
      }
    }]
  });
  window.addEventListener('resize', function () { chart.resize(); });
})();
