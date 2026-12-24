// EntryNav2 CarPlay Installer: installs and updates EntryNav2-CarPlay on the head unit over SSH.
package main

import (
	"embed"
	"io/fs"
	"log"

	"github.com/wailsapp/wails/v2"
	"github.com/wailsapp/wails/v2/pkg/options"
	"github.com/wailsapp/wails/v2/pkg/options/assetserver"
)

//go:embed all:frontend/dist
var assets embed.FS

// version is set with -ldflags "-X main.version=1.2.3".
var version = "0.0.0-dev"

func main() {
	dist, err := fs.Sub(assets, "frontend/dist")
	if err != nil {
		log.Fatal(err)
	}
	app, err := NewApp()
	if err != nil {
		log.Fatal(err)
	}
	err = wails.Run(&options.App{
		Title:       "EntryNav2 CarPlay Installer",
		Width:       1040,
		Height:      760,
		MinWidth:    820,
		MinHeight:   600,
		AssetServer: &assetserver.Options{Assets: dist},
		OnStartup:   app.startup,
		OnShutdown:  app.shutdown,
		Bind:        []interface{}{app},
	})
	if err != nil {
		log.Fatal(err)
	}
}
