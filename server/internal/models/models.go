package models

import "time"

// StoreApp is a Switch NRO application listed in the store.
// All timestamps are Unix milliseconds.
type StoreApp struct {
	ID          string `gorm:"primaryKey;size:64"`
	Title       string `gorm:"size:255;not null;default:''"`
	Summary     string `gorm:"type:text;not null"`
	Description string `gorm:"type:text;not null"`
	Category    string `gorm:"size:64;not null;default:'其他'"`
	Developer   string `gorm:"size:255;not null;default:''"`
	Icon        string `gorm:"size:255;not null;default:''"`
	// Source 决定下载来源：upload 用本应用上传的版本，container 直接跟随最新的容器版本。
	Source      string `gorm:"size:32;not null;default:'upload'"`
	Screenshots string `gorm:"type:text;not null"`
	Featured    bool   `gorm:"not null;default:false"`
	Published   bool   `gorm:"not null;default:true"`
	Downloads   int64  `gorm:"not null;default:0"`
	CreatedAt   int64  `gorm:"not null;autoCreateTime:false"`
	UpdatedAt   int64  `gorm:"not null;autoUpdateTime:false"`
}

func (StoreApp) TableName() string { return "apps" }

// Version is a downloadable build of a StoreApp.
type Version struct {
	ID        uint   `gorm:"primaryKey;autoIncrement"`
	AppID     string `gorm:"size:64;not null;index;uniqueIndex:uk_versions_app_version"`
	Version   string `gorm:"size:64;not null;uniqueIndex:uk_versions_app_version"`
	Changelog string `gorm:"type:text;not null"`
	Filename  string `gorm:"size:255;not null;default:''"`
	Size      int64  `gorm:"not null;default:0"`
	SHA256    string `gorm:"size:64;not null;default:''"`
	CreatedAt int64  `gorm:"not null;autoCreateTime:false"`
}

func (Version) TableName() string { return "versions" }

// 小程序审核状态。Published 只表示上线/下线，是否能出现在公开商店由
// ReviewStatus 决定：只有 approved 且 published 的小程序才对外可见。
const (
	ReviewPending  = "pending"
	ReviewApproved = "approved"
	ReviewRejected = "rejected"
)

// 待审核内容的类型：stable 为常规版本，gray 为灰度版本。
const (
	PendingStable = "stable"
	PendingGray   = "gray"
)

// MiniApp is an NXKit mini program; its package payload lives on disk under
// <DATA_DIR>/miniapps/<id>/package/.
type MiniApp struct {
	ID          string `gorm:"primaryKey;size:64"`
	Title       string `gorm:"size:255;not null;default:''"`
	Summary     string `gorm:"type:text;not null"`
	Description string `gorm:"type:text;not null"`
	Category    string `gorm:"size:64;not null;default:'其他'"`
	Developer   string `gorm:"size:255;not null;default:''"`
	Version     string `gorm:"size:64;not null;default:'1.0.0'"`
	Icon        string `gorm:"size:255;not null;default:''"`
	Featured    bool   `gorm:"not null;default:false"`
	Sort        int    `gorm:"not null;default:0"`
	Published   bool   `gorm:"not null;default:true"`
	Downloads   int64  `gorm:"not null;default:0"`
	Opens       int64  `gorm:"not null;default:0"`
	UV          int64  `gorm:"not null;default:0"`
	// 审核状态：pending / approved / rejected，ReviewNote 为驳回理由。
	ReviewStatus string `gorm:"size:16;not null;default:'approved';index"`
	ReviewNote   string `gorm:"size:1000;not null;default:''"`
	// OwnerKeyHash 是投稿人开发者密钥的 sha256；上传者凭密钥维护自己的小程序。
	OwnerKeyHash string `gorm:"size:64;not null;default:'';index"`
	// 待审核的新版本：更新不会覆盖线上包，先解包到 pending 目录，审核通过后再替换。
	PendingKind        string `gorm:"size:16;not null;default:''"`
	PendingVersion     string `gorm:"size:64;not null;default:''"`
	PendingSize        int64  `gorm:"not null;default:0"`
	PendingIcon        string `gorm:"size:255;not null;default:''"`
	PendingPercent     int    `gorm:"not null;default:0"`
	PendingWhitelist   string `gorm:"size:4000;not null;default:''"`
	PendingSubmittedAt int64  `gorm:"not null;default:0"`
	// 灰度发布：可见性按设备比例 + 白名单；Version 为稳定版本，GrayVersion 为灰度版本。
	VisiblePercent   int    `gorm:"not null;default:100"`
	VisibleWhitelist string `gorm:"size:4000;not null;default:''"`
	GrayVersion      string `gorm:"size:64;not null;default:''"`
	GrayPercent      int    `gorm:"not null;default:0"`
	GrayWhitelist    string `gorm:"size:4000;not null;default:''"`
	CreatedAt        int64  `gorm:"not null;autoCreateTime:false"`
	UpdatedAt        int64  `gorm:"not null;autoUpdateTime:false"`
}

func (MiniApp) TableName() string { return "miniapps" }

// MiniAppOpen 记录某设备打开过某小程序，用于统计 UV（独立设备数）。
// (miniapp_id, device_id) 唯一，同一设备重复打开只算一次 UV。
type MiniAppOpen struct {
	ID        uint64 `gorm:"primaryKey;autoIncrement"`
	MiniAppID string `gorm:"size:64;not null;index;uniqueIndex:uk_miniapp_open_app_device,priority:1"`
	DeviceID  string `gorm:"size:64;not null;index;uniqueIndex:uk_miniapp_open_app_device,priority:2"`
	CreatedAt int64  `gorm:"not null;autoCreateTime:false"`
}

func (MiniAppOpen) TableName() string { return "miniapp_opens" }

// ContainerRelease 是容器本体（NXMiniApp NRO）的一个可下载版本，
// 文件存于 <DATA_DIR>/releases/ 下。Published/Downloads 不带 default 标签，
// 保证零值也会显式写入（避免被数据库默认值覆盖）。
type ContainerRelease struct {
	ID        uint   `gorm:"primaryKey;autoIncrement"`
	Version   string `gorm:"size:64;not null;uniqueIndex"`
	Notes     string `gorm:"type:text;not null"`
	Filename  string `gorm:"size:255;not null;default:''"`
	Size      int64  `gorm:"not null"`
	SHA256    string `gorm:"size:64;not null;default:''"`
	Downloads int64  `gorm:"not null"`
	Published bool   `gorm:"not null"`
	CreatedAt int64  `gorm:"not null;autoCreateTime:false"`
}

func (ContainerRelease) TableName() string { return "container_releases" }

// DocPage 是文档站的一个页面；Content 为主内容区 HTML（不含页面骨架）。
type DocPage struct {
	Path      string `gorm:"primaryKey;size:128"`
	Title     string `gorm:"size:255;not null;default:''"`
	Meta      string `gorm:"size:255;not null;default:''"`
	Content   string `gorm:"type:longtext;not null"`
	UpdatedAt int64  `gorm:"not null;autoUpdateTime:false"`
}

func (DocPage) TableName() string { return "doc_pages" }

// ContentItem 是首页可配置的内容位：Kind 为 banner（横幅）或 news（资讯）。
// LinkType 决定点击行为：none 不响应、miniapp 启动 LinkTarget 小程序、
// news 打开资讯详情。
type ContentItem struct {
	ID         uint   `gorm:"primaryKey;autoIncrement"`
	Kind       string `gorm:"size:16;not null;index"`
	Title      string `gorm:"size:255;not null;default:''"`
	Summary    string `gorm:"type:text;not null"`
	Body       string `gorm:"type:longtext;not null"`
	Cover      string `gorm:"size:255;not null;default:''"`
	LinkType   string `gorm:"size:16;not null;default:'none'"`
	LinkTarget string `gorm:"size:255;not null;default:''"`
	Sort       int    `gorm:"not null;default:0"`
	Published  bool   `gorm:"not null;default:true"`
	// 曝光量（PV）与独立设备数（UV），由客户端点击资讯时上报。
	Views     int64 `gorm:"not null;default:0"`
	UV        int64 `gorm:"not null;default:0"`
	CreatedAt int64 `gorm:"not null;autoCreateTime:false"`
	UpdatedAt int64 `gorm:"not null;autoUpdateTime:false"`
}

func (ContentItem) TableName() string { return "content_items" }

// ContentOpen 记录某设备看过某条首页内容（资讯），用于统计 UV。
// (content_id, device_id) 唯一，同一设备重复点击只算一次 UV。
type ContentOpen struct {
	ID        uint64 `gorm:"primaryKey;autoIncrement"`
	ContentID uint   `gorm:"not null;index;uniqueIndex:uk_content_open_item_device,priority:1"`
	DeviceID  string `gorm:"size:64;not null;index;uniqueIndex:uk_content_open_item_device,priority:2"`
	CreatedAt int64  `gorm:"not null;autoCreateTime:false"`
}

func (ContentOpen) TableName() string { return "content_opens" }

// Setting 是服务端的键值配置，例如 home.miniapp_id 指定首页小程序。
type Setting struct {
	Key   string `gorm:"primaryKey;size:64"`
	Value string `gorm:"type:text;not null"`
}

func (Setting) TableName() string { return "settings" }

// Announcement 是客户端启动时展示的公告。客户端本地记录已展示过的最后 ID，
// 同一条公告在每台设备上只弹一次。
type Announcement struct {
	ID        uint   `gorm:"primaryKey;autoIncrement"`
	App       string `gorm:"size:32;not null;default:'cloud';index"`
	Title     string `gorm:"size:255;not null;default:''"`
	Body      string `gorm:"type:text;not null"`
	Published bool   `gorm:"not null;default:true"`
	CreatedAt int64  `gorm:"not null;autoCreateTime:false"`
	UpdatedAt int64  `gorm:"not null;autoUpdateTime:false"`
}

func (Announcement) TableName() string { return "announcements" }

// ActivationCode 是后台生成的授权码：AnyCloud 的后台下载由它解锁，
// 一码绑定一台设备。DeviceId 为空表示还没被任何设备用过。
type ActivationCode struct {
	Code      string     `gorm:"primaryKey;size:32"`
	DeviceId  string     `gorm:"size:64;not null;default:''"`
	CreatedAt time.Time  `gorm:"not null"`
	BoundAt   *time.Time `gorm:"null"`
}

func (ActivationCode) TableName() string { return "activation_codes" }

// VisitEvent 是客户端上报的一次使用事件：
// open 为启动（用于 PV / UV），page 为切换页面（用于页面 PV）。
type VisitEvent struct {
	ID        uint64 `gorm:"primaryKey;autoIncrement"`
	App       string `gorm:"size:32;not null;default:'cloud';index"`
	DeviceID  string `gorm:"size:64;not null;index"`
	Event     string `gorm:"size:16;not null;default:'open'"`
	Page      string `gorm:"size:64;not null;default:''"`
	Version   string `gorm:"size:64;not null;default:''"`
	CreatedAt int64  `gorm:"not null;autoCreateTime:false;index"`
}

func (VisitEvent) TableName() string { return "visit_events" }
