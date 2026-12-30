/* SPDX-License-Identifier: 0BSD */
#include "ads.h"
#include "cookies.h"

#include <stdlib.h>
#include <string.h>

/* Each one stands for all that's below it. With a path, only what begins like
 * that. In order: ads_known() looks things up by halves. */
static const char *const hosts[] = {
	"2mdn.net", "33across.com", "360yield.com", "3lift.com", "4dex.io",
	"a-ads.com", "a-mo.net", "aaxads.com", "ad-delivery.net",
	"ad-stir.com", "ad.gt", "ad4m.at", "adblade.com", "adbutler.com",
	"adcash.com", "adcolony.com", "adform.net", "adformdsp.net",
	"adfox.ru", "adgrx.com", "adhigh.net", "adition.com", "adkernel.com",
	"adlightning.com", "adloox.com", "adlooxtracking.com",
	"admanmedia.com", "admaru.com", "admatic.com.tr", "admixer.net",
	"admob.com", "adnium.com", "adnxs-simple.com", "adnxs.com",
	"adobedc.net", "adotmob.com", "adplugg.com",
	"adpushup.com", "adrecover.com", "adriver.ru", "adroll.com",
	"ads-twitter.com", "ads.linkedin.com", "ads.pinterest.com",
	"ads.reddit.com", "ads.tiktok.com", "ads.twitter.com",
	"ads.yahoo.com", "adsafeprotected.com", "adservice.google.com",
	"adskeeper.com", "adsrvr.org", "adsterra.com", "adswizz.com",
	"adsymptotic.com", "adtechus.com", "adtelligent.com", "adthrive.com",
	"adtng.com", "adtrafficquality.google", "advertising.com",
	"adyoulike.com", "adzerk.net", "affec.tv", "agkn.com",
	"alexametrics.com", "amazon-adsystem.com", "amplitude.com",
	"amung.us", "an.facebook.com", "an.yandex.ru", "aniview.com",
	"app-measurement.com", "appier.net", "appnexus.com", "apxlv.com",
	"atdmt.com", "bannersnack.com", "bat.bing.com", "bidgear.com",
	"bidr.io", "bidswitch.net", "bidtellect.com", "bidvertiser.com",
	"bizible.com", "blismedia.com", "bluecava.com", "bluekai.com",
	"bounceexchange.com", "branch.io", "brightcom.com", "browsiprod.com",
	"bttrack.com", "buysellads.com", "buysellads.net", "buzzoola.com",
	"c3metrics.com", "casalemedia.com", "chartbeat.com", "chartbeat.net",
	"clarity.ms", "clickadu.com", "clickcease.com", "clickcertain.com",
	"clicktale.net", "clicky.com", "cnzz.com", "company-target.com",
	"confiant-integrations.net", "connatix.com", "connectad.io",
	"connexity.net", "contextweb.com", "convertro.com", "cootlogix.com",
	"cpmstar.com", "cpx.to", "crazyegg.com", "creativecdn.com",
	"criteo.com", "criteo.net", "crwdcntrl.net", "ct.pinterest.com",
	"cxense.com", "deepintent.com", "demdex.net", "disqusads.com",
	"districtm.io", "dotomi.com", "doubleclick.net", "doubleverify.com",
	"dpmsrv.com", "dtscout.com", "dynad.net", "e-planning.net",
	"effectivemeasure.net", "emxdgt.com", "erne.co",
	"everesttech.net", "exelator.com", "exoclick.com", "exosrv.com",
	"exponential.com", "eyeota.net", "eyereturn.com", "facebook.com/tr",
	"fastclick.net", "flashtalking.com", "flurry.com", "fout.jp",
	"freewheel.tv", "fullstory.com", "fwmrm.net", "gammaplatform.com",
	"geniee.co.jp", "go-mpulse.net", "google-analytics.com",
	"googleadservices.com", "googlesyndication.com",
	"googletagmanager.com", "googletagservices.com", "grapeshot.co.uk",
	"gumgum.com", "heapanalytics.com", "histats.com", "hitbox.com",
	"hotjar.com", "hotjar.io", "hybrid.ai", "id5-sync.com",
	"imasdk.googleapis.com", "imrworldwide.com", "indexww.com",
	"infolinks.com", "inmobi.com", "innovid.com", "inspectlet.com",
	"intentiq.com", "intergi.com", "iperceptions.com", "ipredictive.com",
	"ispot.tv", "jivox.com", "juicyads.com", "justpremium.com",
	"kargo.com", "kochava.com", "krxd.net", "ladsp.com",
	"lijit.com", "linksynergy.com", "liveintent.com", "liveramp.com",
	"lkqd.net", "log.pinterest.com", "loopme.me", "lotame.com",
	"luckyorange.com", "mail.ru/counter", "marketo.net", "mathtag.com",
	"mc.yandex.com", "mc.yandex.ru", "media.net", "media6degrees.com",
	"mediago.io", "mediamath.com", "mediaplex.com", "mediavine.com",
	"mfadsrvr.com", "mgid.com", "minutemedia-prebid.com", "mixpanel.com",
	"ml314.com", "moatads.com", "moatpixel.com",
	"mookie1.com", "mopub.com", "mouseflow.com", "mxpnl.com",
	"mxptint.net", "narrative.io", "nativo.com", "netmng.com",
	"netseer.com", "newrelic.com/jserrors", "nr-data.net", "ntv.io",
	"omnitagjs.com", "omtrdc.net", "onaudience.com", "onclickads.net",
	"onetag-sys.com", "openwebads.com", "openx.net", "optimatic.com",
	"orbsrv.com", "outbrain.com", "outbrainimg.com", "ownlocal.com",
	"parsely.com", "perfectmarket.com", "permutive.app", "permutive.com",
	"petametrics.com", "pixel.facebook.com", "pixel.reddit.com",
	"pixel.wp.com", "playground.xyz", "popads.net", "popcash.net",
	"popin.cc", "postrelease.com", "primis.tech", "propellerads.com",
	"pub.network", "pubgalaxy.com", "publift.com", "pubmatic.com",
	"pubmine.com", "pubnation.com", "pubwise.io", "quantcast.com",
	"quantcount.com", "quantserve.com", "quantummetric.com",
	"rayjump.com", "realsrv.com", "redditstatic.com/ads",
	"reklamstore.com", "revcontent.com", "revjet.com", "rfihub.com",
	"rfihub.net", "richaudience.com", "rlcdn.com", "rtbhouse.com",
	"rtmark.net", "rubiconproject.com", "rudderstack.com",
	"sail-horizon.com", "sascdn.com", "scarabresearch.com",
	"scorecardresearch.com", "seedtag.com", "segment.com", "segment.io",
	"semasio.net", "serving-sys.com", "sessioncam.com", "sharethis.com",
	"sharethrough.com", "simpli.fi", "sitescout.com", "skimresources.com",
	"smaato.net", "smartadserver.com", "smartlook.com", "smilewanted.com",
	"snigelweb.com", "sonobi.com", "sovrn.com", "spotxchange.com",
	"springserve.com", "stackadapt.com", "startappservice.com",
	"statcounter.com", "stats.wp.com", "steelhousemedia.com",
	"stickyadstv.com", "sundaysky.com", "sunmedia.tv",
	"supersonicads.com", "taboola.com", "tag.crsspxl.com",
	"tagcommander.com", "tapad.com", "tapjoy.com", "teads.tv",
	"the-ozone-project.com", "tidaltv.com",
	"top-fwz1.mail.ru", "tr.snapchat.com", "trackcmp.net",
	"tradedoubler.com", "trafficjunky.net", "trafficstars.com",
	"tremorhub.com", "tribalfusion.com", "triplelift.com", "truoptik.com",
	"trustarc.com/analytics", "tsyndicate.com", "turn.com", "tynt.com",
	"undertone.com", "unrulymedia.com", "valueclick.com", "vdo.ai",
	"venatusmedia.com", "veruta.com", "viads.com", "vidazoo.com",
	"vidible.tv", "viglink.com", "visualwebsiteoptimizer.com",
	"vungle.com", "w55c.net", "webtrends.com", "webtrendslive.com",
	"widespace.com", "www.google.com/adsense", "www.google.com/pagead",
	"yadro.ru", "yieldlab.net", "yieldlove.com", "yieldmo.com",
	"yieldoptimizer.com", "yimg.com/rq/darla", "zedo.com", "zemanta.com",
	"zeotap.com", "zergnet.com", "zqtk.net",
};

const char ads_css[] = "ins.adsbygoogle,[id^=google_ads_],[id^=div-gpt-ad],"
    "[id^=gpt-ad],[id^=taboola-],[id^=outbrain_widget],.OUTBRAIN,"
    ".trc_rbox_container,[data-google-query-id],[data-ad-slot],[data-ad-client]"
    ",[data-freestar-ad],[data-aaad],amp-ad,amp-embed[type=taboola],"
    ".adthrive-ad,.mv-ad-box,.carbonads,#carbonads,[bry-blocked]"
    "{display:none!important}";

bool
ads_host_in(const char *host, const char *list)
{
	size_t n = strlen(list), len = strlen(host);

	return len >= n && same(host + len - n, list) && (len == n || host[len -
	    n - 1] == '.');
}

/* Compare up to where the host's name ends. */
static int
by_host(const char *name, const char *entry)
{
	size_t n = strcspn(entry, "/");
	int c = strncmp(name, entry, n);

	return c != 0 ? c : name[n] != '\0' ? 1 : 0;
}

/* The host's name, and any that it's below of */
static bool
listed(const char *name, const char *path, size_t path_len)
{
	int lo = 0, hi = COUNT(hosts), i;

	while (lo < hi) {
		i = (lo + hi) / 2;
		if (by_host(name, hosts[i]) > 0)
			lo = i + 1;
		else
			hi = i;
	}
	for (i = lo; i < COUNT(hosts) && by_host(name, hosts[i]) == 0; i++) {
		const char *at = strchr(hosts[i], '/');
		size_t n = at != NULL ? strlen(at) : 0;

		if (at == NULL || (path_len >= n && strncmp(path, at, n) == 0 &&
		    (path_len == n || strchr("/?.-_", path[n]) != NULL ||
		    at[n - 1] == '/')))
			return true;
	}
	return false;
}

bool
ads_known(const char *page, const char *url)
{
	struct url u;
	const char *name;

	if (!url_split(url, &u) || u.host[0] == '\0')
		return false;
	if (site_same(page, url))
		return false;
	name = u.host;
	while (name != NULL) {
		if (listed(name, u.path, u.path_len))
			return true;
		name = strchr(name, '.');
		name = name != NULL ? name + 1 : NULL;
	}
	return false;
}
