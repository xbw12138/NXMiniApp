package api

import (
	"bufio"
	"encoding/xml"
	"fmt"
	"io"
	"net/http"
	"strings"
	"sync"
	"time"

	"github.com/gin-gonic/gin"
)

// 有线电视小程序的频道表：服务端定期抓取公开直播源并裁剪成央视 + 卫视，
// 客户端启动时先用内置表秒开，再在后台静默拉取这里的线路，下次启动生效。
// 这样源失效时不用重新发版小程序。

const tvCacheTTL = 30 * time.Minute

var tvCCTVOrder = []string{
	"CCTV-1", "CCTV-2", "CCTV-3", "CCTV-4", "CCTV-5", "CCTV-5+",
	"CCTV-6", "CCTV-7", "CCTV-8", "CCTV-9", "CCTV-10", "CCTV-11",
	"CCTV-12", "CCTV-13", "CCTV-14", "CCTV-15", "CCTV-16", "CCTV-17",
}

var tvCCTVSub = map[string]string{
	"CCTV-1": "综合", "CCTV-2": "财经", "CCTV-3": "综艺",
	"CCTV-4": "中文国际", "CCTV-5": "体育", "CCTV-5+": "体育赛事",
	"CCTV-6": "电影", "CCTV-7": "国防军事", "CCTV-8": "电视剧",
	"CCTV-9": "纪录", "CCTV-10": "科教", "CCTV-11": "戏曲",
	"CCTV-12": "社会与法", "CCTV-13": "新闻", "CCTV-14": "少儿",
	"CCTV-15": "音乐", "CCTV-16": "奥林匹克", "CCTV-17": "农业农村",
}

var tvSatelliteOrder = []string{
	"湖南卫视", "浙江卫视", "江苏卫视", "东方卫视", "北京卫视",
	"广东卫视", "深圳卫视", "安徽卫视", "山东卫视", "湖北卫视",
	"河南卫视", "河北卫视", "天津卫视", "四川卫视", "重庆卫视",
	"辽宁卫视", "黑龙江卫视", "吉林卫视", "内蒙古卫视", "山西卫视",
	"陕西卫视", "甘肃卫视", "青海卫视", "宁夏卫视", "新疆卫视",
	"西藏卫视", "云南卫视", "贵州卫视", "广西卫视", "海南卫视",
	"江西卫视", "东南卫视", "三沙卫视", "香港卫视",
}

// tvM3USources 按顺序尝试，前一个失败自动换下一个。
// 首选本机自建的 iptv-api（docker compose 服务名 iptv，容器内 nginx 听 8080），
// 拿不到再退回公开镜像。
var tvM3USources = []string{
	"http://iptv:8080/m3u",
	"https://cdn.jsdelivr.net/gh/Guovin/iptv-api@gd/output/result.m3u",
	"https://raw.githubusercontent.com/Guovin/iptv-api/gd/output/result.m3u",
}

type tvChannel struct {
	No    string   `json:"no"`
	Name  string   `json:"name"`
	Sub   string   `json:"sub"`
	Group string   `json:"group"`
	URLs  []string `json:"urls"`
}

type tvSnapshot struct {
	channels  []tvChannel
	fetchedAt time.Time
	source    string
}

var tvCache struct {
	sync.Mutex
	snap     *tvSnapshot
	inflight bool
}

// TVChannels 返回可直接播放的央视 + 卫视频道表。
// 首次请求会同步抓取；之后命中缓存，过期时先返回旧数据再后台刷新。
func (e *Env) TVChannels(c *gin.Context) {
	snap, err := tvSnapshotFor()
	if err != nil {
		Abort(c, http.StatusServiceUnavailable, "直播源暂时不可用")
		return
	}
	c.Header("Cache-Control", "public, max-age=300")
	c.JSON(http.StatusOK, gin.H{
		"updated_at": snap.fetchedAt.Unix(),
		"source":     snap.source,
		"channels":   snap.channels,
	})
}

func tvSnapshotFor() (*tvSnapshot, error) {
	tvCache.Lock()
	snap := tvCache.snap
	if snap != nil {
		fresh := time.Since(snap.fetchedAt) < tvCacheTTL
		if !fresh && !tvCache.inflight {
			tvCache.inflight = true
			go func() {
				defer func() {
					tvCache.Lock()
					tvCache.inflight = false
					tvCache.Unlock()
				}()
				if next, err := tvFetch(); err == nil {
					tvCache.Lock()
					tvCache.snap = next
					tvCache.Unlock()
				}
			}()
		}
		tvCache.Unlock()
		return snap, nil
	}
	tvCache.Unlock()

	// 冷启动：同一时间只让一个请求去抓，其余等结果。
	tvCache.Lock()
	defer tvCache.Unlock()
	if tvCache.snap != nil {
		return tvCache.snap, nil
	}
	next, err := tvFetch()
	if err != nil {
		return nil, err
	}
	tvCache.snap = next
	return next, nil
}

func tvFetch() (*tvSnapshot, error) {
	var lastErr error
	for _, src := range tvM3USources {
		body, err := tvDownload(src)
		if err != nil {
			lastErr = err
			continue
		}
		channels := tvParseM3U(body)
		if len(channels) < 10 {
			lastErr = fmt.Errorf("频道数量异常: %d", len(channels))
			continue
		}
		return &tvSnapshot{
			channels:  channels,
			fetchedAt: time.Now(),
			source:    src,
		}, nil
	}
	if lastErr == nil {
		lastErr = fmt.Errorf("没有可用的直播源")
	}
	return nil, lastErr
}

func tvDownload(src string) (string, error) {
	client := &http.Client{Timeout: 15 * time.Second}
	req, err := http.NewRequest(http.MethodGet, src, nil)
	if err != nil {
		return "", err
	}
	req.Header.Set("User-Agent", "NXMiniApp/1.0 (+https://ecfun.cc)")
	resp, err := client.Do(req)
	if err != nil {
		return "", err
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return "", fmt.Errorf("HTTP %d", resp.StatusCode)
	}
	// 公开源正常在 1MB 以内，节目单 xml 有 7 MB 量级，限制放宽到 16MB。
	data, err := io.ReadAll(io.LimitReader(resp.Body, 16<<20))
	if err != nil {
		return "", err
	}
	return string(data), nil
}

// tvParseM3U 从 M3U 中挑出央视与卫视，每个频道最多保留 3 条线路（优先 https）。
func tvParseM3U(body string) []tvChannel {
	urlsBy := make(map[string][]string)
	seen := make(map[string]bool)

	scanner := bufio.NewScanner(strings.NewReader(body))
	scanner.Buffer(make([]byte, 64*1024), 1<<20)
	name := ""
	for scanner.Scan() {
		line := strings.TrimSpace(scanner.Text())
		if line == "" {
			continue
		}
		if strings.HasPrefix(line, "#EXTINF") {
			name = tvNormalizeName(tvAttr(line, "tvg-name"))
			if name == "" {
				if idx := strings.LastIndex(line, ","); idx >= 0 {
					name = tvNormalizeName(strings.TrimSpace(line[idx+1:]))
				}
			}
			continue
		}
		if strings.HasPrefix(line, "#") || name == "" {
			continue
		}
		if !tvWanted(name) || !strings.HasPrefix(line, "http") {
			continue
		}
		key := name + "\n" + line
		if seen[key] {
			continue
		}
		seen[key] = true
		urlsBy[name] = append(urlsBy[name], line)
	}

	channels := make([]tvChannel, 0, 64)
	no := 0
	for _, name := range tvCCTVOrder {
		urls := tvPickLines(urlsBy[name])
		if len(urls) == 0 {
			continue
		}
		no++
		channels = append(channels, tvChannel{
			No:    fmt.Sprintf("%03d", no),
			Name:  name,
			Sub:   tvCCTVSub[name],
			Group: "cctv",
			URLs:  urls,
		})
	}
	no = 100
	for _, name := range tvSatelliteOrder {
		urls := tvPickLines(urlsBy[name])
		if len(urls) == 0 {
			continue
		}
		no++
		channels = append(channels, tvChannel{
			No:    fmt.Sprintf("%03d", no),
			Name:  name,
			Sub:   "省级卫视",
			Group: "ws",
			URLs:  urls,
		})
	}
	return channels
}

func tvPickLines(urls []string) []string {
	httpsLines := make([]string, 0, 3)
	httpLines := make([]string, 0, 3)
	for _, u := range urls {
		if strings.HasPrefix(u, "https://") {
			httpsLines = append(httpsLines, u)
		} else {
			httpLines = append(httpLines, u)
		}
	}
	picked := append(tvStreamFirst(httpsLines), tvStreamFirst(httpLines)...)
	if len(picked) > 3 {
		picked = picked[:3]
	}
	return picked
}

// tvStreamFirst 把可直接直播的协议排到前面：自建源里混有短视频 mp4 之类点播文件，
// 它们能通过测速但不是直播流，排在后面避免占掉 Switch 端的首选线路。
func tvStreamFirst(urls []string) []string {
	if len(urls) < 2 {
		return urls
	}
	stream := make([]string, 0, len(urls))
	other := make([]string, 0, len(urls))
	for _, u := range urls {
		lower := strings.ToLower(u)
		path := lower
		if idx := strings.IndexAny(lower, "?#"); idx >= 0 {
			path = lower[:idx]
		}
		if strings.HasSuffix(path, ".m3u8") || strings.HasSuffix(path, ".m3u") ||
			strings.HasSuffix(path, ".flv") {
			stream = append(stream, u)
		} else {
			other = append(other, u)
		}
	}
	return append(stream, other...)
}

// tvNormalizeName 统一 CCTV 台名：公开源里 "CCTV1"、"CCTV-1"、"CCTV5+" 混用，
// 这里统一成有线电视表里的 "CCTV-1" / "CCTV-5+" 形式。
func tvNormalizeName(name string) string {
	n := strings.TrimSpace(name)
	if !strings.HasPrefix(n, "CCTV") {
		return n
	}
	rest := strings.TrimSpace(strings.TrimPrefix(strings.TrimPrefix(n, "CCTV"), "-"))
	if rest == "" {
		return n
	}
	return "CCTV-" + rest
}

func tvWanted(name string) bool {
	if strings.HasPrefix(name, "CCTV-") {
		_, ok := tvCCTVSub[name]
		return ok
	}
	for _, n := range tvSatelliteOrder {
		if n == name {
			return true
		}
	}
	return false
}

func tvAttr(line, key string) string {
	marker := key + "=\""
	idx := strings.Index(line, marker)
	if idx < 0 {
		return ""
	}
	rest := line[idx+len(marker):]
	end := strings.Index(rest, "\"")
	if end < 0 {
		return ""
	}
	return strings.TrimSpace(rest[:end])
}

// ---- 节目单（EPG）----
//
// 节目单是一份 7 MB 量级的 xml，让 Switch 去下不划算（真机上要十几秒且吃堆）。
// 服务端抓下来缓存，客户端只拉「每个台现在在播什么」这份几十 KB 的 JSON。

const epgCacheTTL = 30 * time.Minute

// epgGuideSources 按顺序尝试，每个都拉一遍再合并。客户端自带 guide 地址时用
// ?url= 传上来，不走这张表。
var epgGuideSources = []string{
	// fanmingming 的 e.xml：覆盖最广（央视 18 个 + 卫视 34 个）。
	"https://gh-proxy.com/https://raw.githubusercontent.com/fanmingming/live/main/e.xml",
	"https://raw.githubusercontent.com/fanmingming/live/main/e.xml",
	// 本机 iptv-api 容器产出的那份：内网取，眼下只有央视，但 e.erw.cc 一恢复
	// 或往 config/epg.txt 加源就会变宽，留着当补充与回落。
	"http://iptv:8080/epg/epg.xml",
}

type epgProgramme struct {
	Title string `json:"title"`
	Start int64  `json:"start"`
	Stop  int64  `json:"stop"`
}

type epgSnapshot struct {
	programs  map[string]epgProgramme
	fetchedAt time.Time
	source    string
}

// epgCache 按 guide 地址分开缓存，同一个地址只有一个请求在抓。
var epgCache struct {
	sync.Mutex
	snap     map[string]*epgSnapshot
	inflight map[string]bool
}

// TVEpg 返回每个频道当前在播的节目。频道键就是 m3u 的 tvg-name（"CCTV1"），
// 客户端拿它跟自己的 tvg-name 对。
func (e *Env) TVEpg(c *gin.Context) {
	snap, err := epgSnapshotFor(strings.TrimSpace(c.Query("url")))
	if err != nil {
		Abort(c, http.StatusServiceUnavailable, "节目单暂时不可用")
		return
	}
	programs := gin.H{}
	for id, programme := range snap.programs {
		programs[id] = programme
	}
	c.Header("Cache-Control", "public, max-age=120")
	c.JSON(http.StatusOK, gin.H{
		"updated_at": snap.fetchedAt.Unix(),
		"source":     snap.source,
		"programs":   programs,
	})
}

func epgSnapshotFor(url string) (*epgSnapshot, error) {
	epgCache.Lock()
	if epgCache.snap == nil {
		epgCache.snap = map[string]*epgSnapshot{}
		epgCache.inflight = map[string]bool{}
	}
	snap := epgCache.snap[url]
	if snap != nil {
		fresh := time.Since(snap.fetchedAt) < epgCacheTTL
		if !fresh && !epgCache.inflight[url] {
			epgCache.inflight[url] = true
			go func() {
				defer func() {
					epgCache.Lock()
					epgCache.inflight[url] = false
					epgCache.Unlock()
				}()
				if next, err := epgFetch(url); err == nil {
					epgCache.Lock()
					epgCache.snap[url] = next
					epgCache.Unlock()
				}
			}()
		}
		epgCache.Unlock()
		return snap, nil
	}
	epgCache.Unlock()

	// 冷启动：同步抓一次。在服务端 7 MB 几秒就完事，比让客户端等划算。
	next, err := epgFetch(url)
	if err != nil {
		return nil, err
	}
	epgCache.Lock()
	epgCache.snap[url] = next
	epgCache.Unlock()
	return next, nil
}

// epgKey 频道 id 的规范化键。不同源的写法不一样：容器产出的节目单是 "CCTV-1"
// （跟 m3u 的 tvg-name 一致），fanmingming 的 e.xml 是 "CCTV1"。去掉横杠两边就
// 对得上了，客户端也按同样的规则存。
func epgKey(id string) string {
	return strings.ReplaceAll(id, "-", "")
}

func epgFetch(url string) (*epgSnapshot, error) {
	sources := epgGuideSources
	if url != "" {
		sources = []string{url}
	}
	// 逐个源都拉一遍再合并，而不是命中一个就走：不同源覆盖的频道不一样，先命中
	// 就返回会白扔掉其余的。排在前面的源优先。
	merged := make(map[string]epgProgramme)
	used := make([]string, 0, len(sources))
	var lastErr error
	for _, src := range sources {
		body, err := tvDownload(src)
		if err != nil {
			lastErr = err
			continue
		}
		programs := epgParseGuide(body)
		for id, programme := range programs {
			key := epgKey(id)
			if _, done := merged[key]; done {
				continue
			}
			merged[key] = programme
		}
		if len(programs) > 0 {
			used = append(used, src)
		}
	}
	if len(merged) < 5 {
		if lastErr == nil {
			lastErr = fmt.Errorf("节目单里的频道太少: %d", len(merged))
		}
		return nil, lastErr
	}
	return &epgSnapshot{
		programs:  merged,
		fetchedAt: time.Now(),
		source:    strings.Join(used, ", "),
	}, nil
}

type epgGuideXml struct {
	Programmes []struct {
		Channel string `xml:"channel,attr"`
		Start   string `xml:"start,attr"`
		Stop    string `xml:"stop,attr"`
		Title   string `xml:"title"`
	} `xml:"programme"`
}

// epgParseGuide 挑出每个频道「正在播」的那一条。xml 里每个频道的节目是按时间排的，
// 所以 start <= now < stop 的就是当前节目；一条都没命中（正好跨过节目交界）这个台
// 就不出现在结果里，客户端自己回落到线路数。
func epgParseGuide(body string) map[string]epgProgramme {
	var doc epgGuideXml
	if err := xml.Unmarshal([]byte(body), &doc); err != nil {
		return nil
	}
	now := time.Now()
	out := make(map[string]epgProgramme, 64)
	for _, item := range doc.Programmes {
		if item.Channel == "" || item.Title == "" {
			continue
		}
		if _, done := out[item.Channel]; done {
			continue
		}
		start, err := time.Parse("20060102150405 -0700", item.Start)
		if err != nil || now.Before(start) {
			continue
		}
		stop, stopErr := time.Parse("20060102150405 -0700", item.Stop)
		if stopErr != nil {
			// 缺 stop 就当一小时后结束：有节目名总比空着好。
			stop = start.Add(time.Hour)
		}
		if !now.Before(stop) {
			continue
		}
		out[item.Channel] = epgProgramme{
			Title: item.Title,
			Start: start.Unix(),
			Stop:  stop.Unix(),
		}
	}
	return out
}
