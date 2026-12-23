// Code-based route tree (DESIGN.md §5: no generated routeTree.gen.ts).
import { createRootRoute, createRoute, createRouter, redirect } from '@tanstack/react-router';
import { Layout } from './components/Layout';
import { DashboardPage } from './pages/DashboardPage';
import { SettingsPage } from './pages/SettingsPage';
import { TradePage } from './pages/trade/TradePage';

const rootRoute = createRootRoute({
  component: Layout,
  notFoundComponent: () => <div className="panel">페이지를 찾을 수 없습니다.</div>,
});

const indexRoute = createRoute({
  getParentRoute: () => rootRoute,
  path: '/',
  beforeLoad: () => {
    throw redirect({ to: '/trade' });
  },
});

const tradeRoute = createRoute({ getParentRoute: () => rootRoute, path: '/trade', component: TradePage });
const dashboardRoute = createRoute({ getParentRoute: () => rootRoute, path: '/dashboard', component: DashboardPage });
const settingsRoute = createRoute({ getParentRoute: () => rootRoute, path: '/settings', component: SettingsPage });

const routeTree = rootRoute.addChildren([indexRoute, tradeRoute, dashboardRoute, settingsRoute]);

export const router = createRouter({ routeTree, defaultPreload: 'intent' });

declare module '@tanstack/react-router' {
  interface Register {
    router: typeof router;
  }
}
