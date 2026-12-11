// ---- settings page (?set=1) -------------------------------------------------------------------
function buildSetPane() {
  var host = document.createElement('div');
  host.id = 'setPane';
  host.innerHTML =
    // the key rows and the setup sections live in ONE scroll container
    '<div class="sp-scroll">' +
      '<div class="sp-rows">' +
        '<div class="sp-row">' +
          '<button id="sp_color" class="sp-key"><span class="sp-kn" id="t_spColor">主题</span></button>' +
          '<button id="sp_font" class="sp-key"><span class="sp-kn" id="t_spFont">字体</span></button>' +
                    (RVA_MODE ? '<button id="sp_about" class="sp-key"><span class="sp-kn" id="t_spAbout">关于</span></button>' : '') +
          '<button id="sp_lang" class="sp-key sp-keylang"><b class="sp-v" id="spLangVal">EN</b></button>' +
        '</div>' +
        '<div class="sp-sec">' +
          '<div class="sec-h"><span class="sec-t" id="t_spCards">窗口功能卡片展示</span></div>' +
          '<div class="sp-row sp-cards2">' +
            '<button class="sp-tgl" data-card="engine"><span class="sw"><i></i></span><span class="sp-kn" id="t_spEngine">引擎仪表盘</span></button>' +
            '<button class="sp-tgl" data-card="analysis"><span class="sw"><i></i></span><span class="sp-kn" id="t_spAnalysis">计算评估</span></button>' +
            '<button class="sp-tgl" data-card="setup"><span class="sw"><i></i></span><span class="sp-kn" id="t_spSetup">对局设置</span></button>' +
            '<button class="sp-tgl" data-card="hist"><span class="sw"><i></i></span><span class="sp-kn" id="t_spHist">历史与批量</span></button>' +
          '</div>' +
        '</div>' +
      '</div>' +
      '<div class="sp-setup" id="spSetupBody"></div>' +
    '</div>' +
    '<div class="sp-color" id="spColorBox">' +
      '<div class="sp-color-h"><button id="sp_back" class="btn sq2">&lt;</button>' +
        '<span class="sp-ttl" id="t_spColorTtl">主题</span></div>' +
    '</div>' +
    '<div class="sp-font" id="spFontBox">' +
      '<div class="sp-color-h"><button id="spf_back" class="btn sq2">&lt;</button>' +
        '<span class="sp-ttl" id="t_spFontTtl">字体设置</span></div>' +
      '<div class="spf-body">' +
        '<div class="spf-size">' +
          '<div class="spf-lbl" id="t_fontSize">字体大小</div>' +
          '<div class="spf-seg" id="spf_size">' +
            '<button data-size="small" id="t_fontSmall">较小</button>' +
            '<button data-size="normal" id="t_fontNormal">合适</button>' +
            '<button data-size="large" id="t_fontLarge">较大</button>' +
          '</div>' +
        '</div>' +
                                '<div class="spf-panel">' +
          '<div class="spf-tabs" id="spf_tabs">' +
            '<button type="button" data-tab="ui" id="t_fontTabUi">系统</button>' +
            '<button type="button" data-tab="log" id="t_fontTabLog">提示</button>' +
            '<button type="button" data-tab="num" id="t_fontTabNum">棋子</button>' +
          '</div>' +
          '<div class="spf-list" id="spf_list"></div>' +
                                        '<div class="spf-foot">' +
            '<div class="spf-fbar" id="spf_fbar1">' +
              '<div class="spf-wlbl">' +
                '<span class="spf-lbl2" id="t_fontWeight">粗细</span>' +
                '<b class="spf-wname" id="spf_wNow"></b>' +
              '</div>' +
              '<div class="spf-wsl" id="spf_weight" role="slider" aria-valuemin="1" aria-valuemax="5" aria-valuenow="2">' +
                '<i class="spf-wsl-line"></i>' +
                '<button type="button" class="spf-wdot" data-weight="300"></button>' +
                '<button type="button" class="spf-wdot" data-weight="400"></button>' +
                '<button type="button" class="spf-wdot" data-weight="500"></button>' +
                '<button type="button" class="spf-wdot" data-weight="700"></button>' +
                '<button type="button" class="spf-wdot" data-weight="900"></button>' +
              '</div>' +
              '<button type="button" id="spf_italic" class="spf-it" aria-pressed="false">斜体</button>' +
              '<button type="button" id="spf_ok" class="btn spf-ok">确定</button>' +
            '</div>' +
            '<div class="spf-fbar spf-fbar-stone" id="spf_stoneRow" hidden>' +
              '<div class="spf-stones flat" id="spf_stones" hidden>' +
                '<div class="spf-stone blk"><span id="spf_stone_b">1</span></div>' +
                '<div class="spf-stone wht"><span id="spf_stone_w">2</span></div>' +
              '</div>' +
              '<div class="spf-seg spf-numseg" id="spf_numsize" hidden>' +
                '<button type="button" data-numsize="small" id="t_fontNumSmall">小</button>' +
                '<button type="button" data-numsize="normal" id="t_fontNumNormal">中</button>' +
                '<button type="button" data-numsize="large" id="t_fontNumLarge">大</button>' +
              '</div>' +
              '<div class="spf-seg spf-stoneseg" id="spf_stonestyle" hidden>' +
                '<button type="button" data-stone="real" id="t_fontStoneReal">仿真</button>' +
                '<button type="button" data-stone="jade" id="t_fontStoneJade">玉石</button>' +
                '<button type="button" data-stone="flat" id="t_fontStoneFlat">扁平</button>' +
              '</div>' +
            '</div>' +
          '</div>' +
        '</div>' +
      '</div>' +
    '</div>' +
    '<div class="sp-about" id="spAboutBox">' +
      '<div class="sp-color-h"><button id="spa_back" class="btn sq2">&lt;</button>' +
        '<span class="sp-ttl" id="t_spAboutTtl">关于</span></div>' +
      '<div class="spa-body" id="spa_body"></div>' +
    '</div>';
  document.body.appendChild(host);

    var nav = document.createElement('nav');
  nav.className = 'sp-nav';
  nav.innerHTML =
    '<button type="button" class="sp-nav-item on" id="sp_engine" data-page="engine"><span class="sp-kn" id="t_spEnginePage">引擎</span></button>' +
    '<button type="button" class="sp-nav-item" id="sp_font" data-page="font"><span class="sp-kn" id="t_spFont">字体</span></button>' +
    '<button type="button" class="sp-nav-item" id="sp_color" data-page="theme"><span class="sp-kn" id="t_spColor">主题</span></button>' +
    '<button type="button" class="sp-nav-item" id="sp_display" data-page="display"><span class="sp-kn" id="t_spDisplay">显示</span></button>' +
    '<button type="button" class="sp-nav-item" id="sp_about" data-page="about"><span class="sp-kn" id="t_spAbout">关于</span></button>' +
    '<span class="grow"></span>' +
    '<button type="button" class="sp-nav-item sp-langbtn" id="sp_lang"><b class="sp-v" id="spLangVal">EN</b></button>';
  host.insertBefore(nav, host.firstChild);

  var main = document.createElement('div');
  main.className = 'sp-main';
  host.appendChild(main);
  function mkPage(name, on) {
    var p = document.createElement('div');
    p.className = 'sp-page' + (on ? ' on' : '');
    p.setAttribute('data-page', name);
    p.id = 'spPage' + name.charAt(0).toUpperCase() + name.slice(1);
    main.appendChild(p);
    return p;
  }
  var pEngine = mkPage('engine', true);
  var pFont = mkPage('font');
  var pTheme = mkPage('theme');
  var pDisplay = mkPage('display');
  var pAbout = mkPage('about');

    var colorBox = document.getElementById('spColorBox');
  var colorHead = colorBox ? colorBox.querySelector('.sp-color-h') : null;
  if (colorHead) colorHead.remove();
  if (colorBox) { colorBox.className = 'sp-page-fill'; pTheme.appendChild(colorBox); }
  var cp = document.getElementById('colorPop');
  if (cp && colorBox) { colorBox.appendChild(cp); cp.hidden = true; }

    var fontBox = document.getElementById('spFontBox');
  var fontHead = fontBox ? fontBox.querySelector('.sp-color-h') : null;
  if (fontHead) fontHead.remove();
  if (fontBox) { fontBox.className = 'sp-page-fill'; pFont.appendChild(fontBox); }

    var aboutBox = document.getElementById('spAboutBox');
  var aboutHead = aboutBox ? aboutBox.querySelector('.sp-color-h') : null;
  if (aboutHead) aboutHead.remove();
  if (aboutBox) { aboutBox.className = 'sp-page-fill'; pAbout.appendChild(aboutBox); }

    var scroll = host.querySelector('.sp-scroll');
  var cardSec = scroll ? scroll.querySelector('.sp-rows .sp-sec') : null;
  if (scroll) scroll.remove();

    var sc = document.querySelector('.card[data-id="setup"]');
  if (sc) {
    var engHost = document.createElement('div');
    engHost.className = 'sp-page-scroll sp-setup';
    pEngine.appendChild(engHost);
    var disHost = document.createElement('div');
    disHost.className = 'sp-page-scroll sp-setup';
    pDisplay.appendChild(disHost);
    function embedSec(sec, into) {
      if (!sec || !into) return;
      var w = document.createElement('section');
      w.className = 'card sp-embed';
      w.appendChild(sec);
      into.appendChild(w);
    }
        var gameSec = sc.querySelector('.sec[data-sec="game"]');
    var engSec = sc.querySelector('.sec[data-sec="engine"]');
    var viewSec = sc.querySelector('.sec[data-sec="view"]');
    var powerGrp = sc.querySelector('#powerGrp');
    embedSec(gameSec, engHost);
    embedSec(engSec, engHost);
    embedSec(powerGrp, engHost);
    embedSec(viewSec, disHost);
    if (cardSec && !RVA_MODE) {
      var cardWrap = document.createElement('div');
      cardWrap.className = 'sp-rows';
      cardWrap.appendChild(cardSec);
      disHost.appendChild(cardWrap);
    }
    sc.remove();
  }
}

function spShowPage(name) {
  var pane = document.getElementById('setPane');
  if (!pane) return;
  [].forEach.call(pane.querySelectorAll('.sp-nav-item[data-page]'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-page') === name);
  });
  [].forEach.call(pane.querySelectorAll('.sp-page'), function (p) {
    p.classList.toggle('on', p.getAttribute('data-page') === name);
  });
}

function setColorView(on) {
  if (!on) { try { closeColorPop(); } catch (eC0) {} return; }
  spShowPage('theme');
  try { openColorPop(); } catch (eC1) {}
}

function setAboutView(on) {
  if (!on) return;
  spShowPage('about');
  try { RVA_MODE ? renderReviewAbout() : renderTrainerSettingsAbout(); } catch (eA0) {}
}

function renderTrainerSettingsAbout() {
  var b = document.getElementById('spa_body');
  if (!b) return;
  var desc = (S.lang === 'en')
    ? 'Gomoku trainer · Desktop GomokuTrainer'
    : '五子棋训练器 · Desktop GomokuTrainer';
  b.innerHTML =
    '<div class="ab-app">' + escHtml(T('aboutApp')) + '</div>' +
    '<div class="ab-ver">' + escHtml(T('aboutVer')) + ' <b>v' + escHtml(APP_VERSION) + '</b></div>' +
    '<div class="ab-note">' + escHtml(desc) + '</div>' +
    renderAboutSys();
}
function renderReviewAbout() {
  var body = document.getElementById('spa_body');
  if (!body) return;
  var h = '';
  h += '<div class="ab-app">' + escHtml(T('raApp')) + '</div>';
  h += '<div class="ab-ver">' + escHtml(T('aboutVer')) + ' <b>v' + escHtml(APP_VERSION) + '</b></div>';
  h += '<div class="ab-lic">' + escHtml(T('raTag')) + '</div>';
  h += renderAboutSys();
  h += '<div class="ab-h2">' + escHtml(T('aboutGuide')) + '</div>';
  (T('raGuideList') || []).forEach(function (sec) {
    h += '<div class="ab-g-sec"><div class="ab-g-t">' + escHtml(sec.t) + '</div>';
    (sec.ps || []).forEach(function (p) { h += '<p class="ab-g-p">' + abEsc(p) + '</p>'; });
    h += '</div>';
  });
  h += '<div class="ab-h2">' + escHtml(T('aboutFeat')) + '</div><ul class="ab-ul">';
  (T('raFeatList') || []).forEach(function (x) { h += '<li>' + abEsc(x) + '</li>'; });
  h += '</ul>';
  h += '<div class="ab-h2">' + escHtml(T('aboutOss')) + '</div>';
  h += '<table class="ab-tb"><tbody>';
  (T('aboutOssList') || []).forEach(function (r) {
    h += '<tr><td class="ab-n">' + abEsc(r[0]) + '</td><td class="ab-d">' + abEsc(r[1]) +
         '</td><td class="ab-l">' + abEsc(r[2]) + '</td></tr>';
  });
  h += '</tbody></table>';
  h += '<div class="ab-lic">' + escHtml(T('aboutOssNote')) + '</div>';
  h += '<div class="ab-h2">' + escHtml(T('aboutLic')) + '</div>';
  h += '<div class="ab-lic">' + abEsc(T('aboutLicText')) + '</div>';
  h += '<div class="ab-h2">' + escHtml(T('aboutUpdates')) + '</div>';
  (T('raUpdateList') || []).forEach(function (sec) {
    var items = (sec && sec.items) || [];
    if (!items.length) return;
    if (sec.v) h += '<div class="ab-vtag">v' + escHtml(sec.v) + '</div>';
    h += '<ul class="ab-ul ab-news">';
    items.forEach(function (x) { h += '<li>' + abEsc(x) + '</li>'; });
    h += '</ul>';
  });
  body.innerHTML = h;
}

