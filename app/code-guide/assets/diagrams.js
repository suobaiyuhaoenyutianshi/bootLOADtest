(function () {
  if (typeof mermaid === 'undefined') return;
  mermaid.initialize({
    startOnLoad: false,
    theme: 'base',
    securityLevel: 'loose',
    themeVariables: {
      fontFamily: '"InstrumentSans","Microsoft YaHei","PingFang SC",sans-serif',
      fontSize: '13px',
      primaryColor: '#e8f0fb',
      primaryTextColor: '#15181e',
      primaryBorderColor: '#0b63ce',
      lineColor: '#5c6470',
      secondaryColor: '#fff3e8',
      tertiaryColor: '#f5f6f8',
      clusterBkg: '#ffffff',
      clusterBorder: '#dce0e6',
      edgeLabelBackground: '#ffffff',
      nodeBorder: '#0b63ce',
      mainBkg: '#e8f0fb',
      textColor: '#15181e'
    },
    flowchart: {
      curve: 'basis',
      htmlLabels: true,
      nodeSpacing: 36,
      rankSpacing: 44,
      padding: 10
    }
  });
  mermaid.run({ querySelector: '.mermaid' });
})();
